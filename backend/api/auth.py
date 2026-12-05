"""
Authentication API endpoints for TeslaLauncher.
Handles registration, login, token refresh, email verification, and password reset.
"""
from datetime import datetime, timedelta
from typing import Optional
from fastapi import APIRouter, Depends, HTTPException, status, Response
from fastapi.security import OAuth2PasswordBearer, OAuth2PasswordRequestForm
from sqlalchemy import select
from sqlalchemy.orm import Session
from pydantic import BaseModel, EmailStr, field_validator
import secrets

from core.auth_crypto import JWTError, hash_password as _hash_password, hash_password_async, jwt_decode, jwt_encode, verify_password as _verify_password, verify_password_async
from core.http_client import http_get

from core.config import settings
from db.database import get_db
from models.models import Account, Device

router = APIRouter()

# OAuth2 scheme for token extraction
oauth2_scheme = OAuth2PasswordBearer(tokenUrl="/api/v1/auth/login")


# Pydantic models
class RegisterRequest(BaseModel):
    email: EmailStr
    password: str

    @field_validator("password")
    @classmethod
    def validate_password(cls, v):
        if len(v) < 8:
            raise ValueError("Password must be at least 8 characters")
        if len(v) > 128:
            raise ValueError("Password too long")
        return v


class LoginRequest(BaseModel):
    email: EmailStr
    password: str


class TokenResponse(BaseModel):
    access_token: str
    refresh_token: str
    token_type: str = "bearer"
    expires_in: int  # seconds


class RefreshRequest(BaseModel):
    refresh_token: str


class MicrosoftAuthRequest(BaseModel):
    """Login using the Minecraft access token obtained from a Microsoft login."""

    token: str
    provider: str = "microsoft"
    player_name: Optional[str] = None

    @field_validator("token")
    @classmethod
    def validate_token(cls, v):
        if not v or not v.strip():
            raise ValueError("Microsoft/Minecraft access token is required")
        return v.strip()


class MicrosoftTokenResponse(TokenResponse):
    """Token response extended with the account identity the client needs."""

    id: int
    uuid: str
    email: str
    email_verified: bool
    auth_provider: str = "microsoft"
    msa_uuid: Optional[str] = None
    player_name: Optional[str] = None


class VerifyEmailRequest(BaseModel):
    token: str


class PasswordResetRequest(BaseModel):
    email: EmailStr


class PasswordResetConfirm(BaseModel):
    token: str
    new_password: str

    @field_validator("new_password")
    @classmethod
    def validate_password(cls, v):
        if len(v) < 8:
            raise ValueError("Password must be at least 8 characters")
        if len(v) > 128:
            raise ValueError("Password too long")
        return v


class AccountResponse(BaseModel):
    id: int
    uuid: str
    email: str
    email_verified: bool
    auth_provider: str = "email"
    player_name: Optional[str] = None
    created_at: datetime
    last_login: Optional[datetime]

    class Config:
        from_attributes = True


# Utility functions
def hash_password(password: str) -> str:
    """Hash a password."""
    return _hash_password(password)


def verify_password(plain_password: str, hashed_password: str) -> bool:
    """Verify a password against its hash."""
    return _verify_password(plain_password, hashed_password)


def _jwt_secret() -> str:
    # The Worker runtime forbids entropy during startup; generate lazily for
    # local dev when no secret is configured. Worker deployments set it via a
    # secret binding (see WorkerBindingsMiddleware).
    if not settings.JWT_SECRET:
        settings.JWT_SECRET = secrets.token_urlsafe(32)
    return settings.JWT_SECRET


def create_access_token(data: dict, expires_delta: Optional[timedelta] = None) -> str:
    """Create a JWT access token."""
    to_encode = data.copy()
    if expires_delta:
        expire = datetime.utcnow() + expires_delta
    else:
        expire = datetime.utcnow() + timedelta(minutes=settings.ACCESS_TOKEN_EXPIRE_MINUTES)
    to_encode.update({"exp": expire, "type": "access"})
    return jwt_encode(to_encode, _jwt_secret(), algorithm=settings.JWT_ALGORITHM)


def create_refresh_token(data: dict, expires_delta: Optional[timedelta] = None) -> str:
    """Create a JWT refresh token."""
    to_encode = data.copy()
    if expires_delta:
        expire = datetime.utcnow() + expires_delta
    else:
        expire = datetime.utcnow() + timedelta(days=settings.REFRESH_TOKEN_EXPIRE_DAYS)
    to_encode.update({"exp": expire, "type": "refresh"})
    return jwt_encode(to_encode, _jwt_secret(), algorithm=settings.JWT_ALGORITHM)


def decode_token(token: str) -> dict:
    """Decode and validate a JWT token."""
    try:
        payload = jwt_decode(token, _jwt_secret(), algorithms=[settings.JWT_ALGORITHM])
        return payload
    except JWTError:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid token",
            headers={"WWW-Authenticate": "Bearer"},
        )


def get_current_account(
    token: str = Depends(oauth2_scheme),
    db: Session = Depends(get_db)
) -> Account:
    """Get current authenticated account from access token."""
    payload = decode_token(token)

    if payload.get("type") != "access":
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid token type",
        )

    account_id = payload.get("sub")
    if not account_id:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid token payload",
        )

    result = db.execute(select(Account).where(Account.id == int(account_id)))
    account = result.scalar_one_or_none()

    if not account:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Account not found",
        )

    return account


def require_microsoft_account(
    current_account: Account = Depends(get_current_account),
) -> Account:
    """Require the account to have been created through Microsoft/Minecraft auth.

    Tesla Cloud sync is intentionally limited to users who sign in with the
    same Microsoft account they use for Minecraft. Email/password accounts may
    still exist for other API features, but they cannot access sync data.
    """
    if (current_account.auth_provider or "email") != "microsoft":
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="Tesla Cloud sync requires a Microsoft account",
        )
    return current_account
@router.post("/register", response_model=AccountResponse, status_code=status.HTTP_201_CREATED)
async def register(
    request: RegisterRequest,
    db: Session = Depends(get_db)
):
    """Register a new account."""
    # Check if email already exists
    result = db.execute(select(Account).where(Account.email == request.email))
    existing = result.scalar_one_or_none()
    if existing:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Email already registered"
        )

    # Create account
    verification_token = secrets.token_urlsafe(32)
    account = Account(
        email=request.email,
        password_hash=await hash_password_async(request.password),
        email_verified=False,
        verification_token=verification_token,
        verification_token_expires=datetime.utcnow() + timedelta(hours=24)
    )
    db.add(account)
    db.commit()
    db.refresh(account)

    # TODO: Send verification email
    # For development, we'll return the token in response
    # In production, send via email service

    return AccountResponse.model_validate(account)


@router.post("/login", response_model=TokenResponse)
async def login(
    request: LoginRequest,
    db: Session = Depends(get_db)
):
    """Login and get access/refresh tokens."""
    result = db.execute(select(Account).where(Account.email == request.email))
    account = result.scalar_one_or_none()

    if not account or not await verify_password_async(request.password, account.password_hash):
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid email or password"
        )

    # Update last login
    account.last_login = datetime.utcnow()
    db.commit()

    # Create tokens
    access_token = create_access_token({"sub": str(account.id), "email": account.email})
    refresh_token = create_refresh_token({"sub": str(account.id)})

    return TokenResponse(
        access_token=access_token,
        refresh_token=refresh_token,
        expires_in=settings.ACCESS_TOKEN_EXPIRE_MINUTES * 60
    )


@router.post("/microsoft", response_model=MicrosoftTokenResponse)
async def login_with_microsoft(
    request: MicrosoftAuthRequest,
    db: Session = Depends(get_db),
):
    """Sign in with the Minecraft account that was authenticated via Microsoft.

    The launcher sends the short-lived Minecraft access token it already holds
    after the normal Microsoft login flow. We validate that token directly with
    Mojang/Microsoft instead of trusting a client supplied player name, then
    create (or reuse) the matching Tesla Cloud account and issue our own JWT.
    """
    if request.provider.lower() != "microsoft":
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Unsupported authentication provider",
        )

    try:
        status_code, body = await http_get(
            "https://api.minecraftservices.com/minecraft/profile",
            headers={
                "Authorization": f"Bearer {request.token}",
                "Accept": "application/json",
            },
            timeout=15.0,
        )
    except Exception:
        raise HTTPException(
            status_code=status.HTTP_502_BAD_GATEWAY,
            detail="Could not verify the Microsoft account with Minecraft services",
        )

    if status_code == 401:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid or expired Microsoft/Minecraft token",
        )
    if status_code != 200:
        raise HTTPException(
            status_code=status.HTTP_502_BAD_GATEWAY,
            detail="Minecraft services rejected the token verification request",
        )

    try:
        import json as _json
        profile = _json.loads(body)
    except ValueError:
        raise HTTPException(
            status_code=status.HTTP_502_BAD_GATEWAY,
            detail="Invalid response from Minecraft services",
        )

    msa_uuid = (profile.get("id") or "").strip()
    player_name = (profile.get("name") or request.player_name or "").strip()
    if not msa_uuid:
        raise HTTPException(
            status_code=status.HTTP_502_BAD_GATEWAY,
            detail="Minecraft services did not return a player identity",
        )

    # Deterministic, non-routable email keeps the existing unique-email schema
    # while ensuring these accounts can only be entered through Microsoft auth.
    account_email = f"{msa_uuid}@msa.teslalauncher.invalid"

    result = db.execute(select(Account).where(Account.msa_uuid == msa_uuid))
    account = result.scalar_one_or_none()

    if not account:
        result = db.execute(select(Account).where(Account.email == account_email))
        account = result.scalar_one_or_none()

    if account:
        account.auth_provider = "microsoft"
        account.msa_uuid = msa_uuid
        if player_name:
            account.player_name = player_name
        account.email_verified = True
    else:
        account = Account(
            email=account_email,
            password_hash=await hash_password_async(secrets.token_urlsafe(48)),
            email_verified=True,
            auth_provider="microsoft",
            msa_uuid=msa_uuid,
            player_name=player_name or None,
        )
        db.add(account)

    account.last_login = datetime.utcnow()
    db.commit()
    db.refresh(account)

    access_token = create_access_token(
        {
            "sub": str(account.id),
            "email": account.email,
            "provider": "microsoft",
        }
    )
    refresh_token = create_refresh_token({"sub": str(account.id)})

    return MicrosoftTokenResponse(
        access_token=access_token,
        refresh_token=refresh_token,
        expires_in=settings.ACCESS_TOKEN_EXPIRE_MINUTES * 60,
        id=account.id,
        uuid=account.uuid,
        email=account.email,
        email_verified=account.email_verified,
        auth_provider="microsoft",
        msa_uuid=account.msa_uuid,
        player_name=account.player_name,
    )


@router.post("/refresh", response_model=TokenResponse)
def refresh_token(
    request: RefreshRequest,
    db: Session = Depends(get_db)
):
    """Refresh access token using refresh token."""
    payload = decode_token(request.refresh_token)

    if payload.get("type") != "refresh":
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid token type"
        )

    account_id = payload.get("sub")
    if not account_id:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid token payload"
        )

    result = db.execute(select(Account).where(Account.id == int(account_id)))
    account = result.scalar_one_or_none()

    if not account:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Account not found"
        )

    # Create new tokens
    access_token = create_access_token({"sub": str(account.id), "email": account.email})
    new_refresh_token = create_refresh_token({"sub": str(account.id)})

    return TokenResponse(
        access_token=access_token,
        refresh_token=new_refresh_token,
        expires_in=settings.ACCESS_TOKEN_EXPIRE_MINUTES * 60
    )


@router.post("/verify-email")
def verify_email(
    request: VerifyEmailRequest,
    db: Session = Depends(get_db)
):
    """Verify email with token."""
    result = db.execute(
        select(Account).where(Account.verification_token == request.token)
    )
    account = result.scalar_one_or_none()

    if not account:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Invalid verification token"
        )

    if account.verification_token_expires and account.verification_token_expires < datetime.utcnow():
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Verification token expired"
        )

    account.email_verified = True
    account.verification_token = None
    account.verification_token_expires = None
    db.commit()

    return {"message": "Email verified successfully"}


@router.post("/password-reset")
def password_reset(
    request: PasswordResetRequest,
    db: Session = Depends(get_db)
):
    """Request password reset."""
    result = db.execute(select(Account).where(Account.email == request.email))
    account = result.scalar_one_or_none()

    # Always return success to prevent email enumeration
    if not account:
        return {"message": "If the email exists, a reset link has been sent"}

    reset_token = secrets.token_urlsafe(32)
    account.reset_token = reset_token
    account.reset_token_expires = datetime.utcnow() + timedelta(hours=1)
    db.commit()

    # TODO: Send reset email with token
    # For development, return token in response
    return {
        "message": "If the email exists, a reset link has been sent",
        "dev_token": reset_token  # Remove in production
    }


@router.post("/password-reset/confirm")
async def password_reset_confirm(
    request: PasswordResetConfirm,
    db: Session = Depends(get_db)
):
    """Confirm password reset with token."""
    result = db.execute(
        select(Account).where(Account.reset_token == request.token)
    )
    account = result.scalar_one_or_none()

    if not account:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Invalid reset token"
        )

    if account.reset_token_expires and account.reset_token_expires < datetime.utcnow():
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="Reset token expired"
        )

    account.password_hash = await hash_password_async(request.new_password)
    account.reset_token = None
    account.reset_token_expires = None
    db.commit()

    return {"message": "Password reset successfully"}


@router.get("/me", response_model=AccountResponse)
def get_current_account_info(
    current_account: Account = Depends(get_current_account)
):
    """Get current authenticated account info."""
    return AccountResponse.model_validate(current_account)


@router.post("/logout")
def logout(
    response: Response,
    current_account: Account = Depends(get_current_account)
):
    """Logout (client-side token removal)."""
    # In a stateless JWT system, logout is client-side
    # For refresh token invalidation, we'd need a token blacklist
    return {"message": "Logged out successfully"}