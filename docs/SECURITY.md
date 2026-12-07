# TeslaLauncher Security Documentation

## Status of this document

This document describes the **target** security architecture of TeslaLauncher. As of `1.0.0`:

- **Implemented**: Argon2id password hashing, JWT access/refresh tokens, SHA-256 content-addressed
  blob storage, `pip-audit` dependency scanning, sensitive runtime files excluded from version control.
- **Planned / not yet implemented**: end-to-end encryption of synced content, SOC 2 controls, the
  full incident-response tooling, GDPR data-export/erasure endpoints, and a formal DPIA.

Items below that are not yet implemented are aspirational and must not be relied upon in a
deployment decision.

## Overview

This document describes the security architecture, threat model, and security controls implemented in TeslaLauncher.

## Threat Model

### Assets

1. **User Credentials** - Email, password hashes, access/refresh tokens
2. **Minecraft Instances** - Mods, configurations, worlds, resource packs
3. **Playtime Data** - Session history, aggregated statistics
4. **Device Information** - Registered devices, push tokens
5. **Authentication Tokens** - Microsoft Minecraft tokens (NOT synced)

### Threat Actors

1. **External Attackers** - Network-based attacks, credential stuffing
2. **Malicious Insiders** - Compromised backend access
3. **Device Thieves** - Physical access to user devices
4. **Malware** - Local credential theft, ransomware

### Attack Surfaces

1. **Authentication API** - Login, registration, password reset
2. **Sync API** - Manifest upload/download, blob transfer
3. **Client Storage** - Local credential storage, session data
4. **Network Communication** - TLS, certificate validation
5. **File System** - Instance directories, temporary files

## Security Controls

### Authentication & Authorization

#### Password Security

- **Algorithm**: Argon2id (memory-hard, resistant to GPU attacks)
- **Parameters**: memory=64MB, iterations=3, parallelism=4
- **Minimum Length**: 8 characters
- **Maximum Length**: 128 characters
- **Breach Checking**: Optional integration with HaveIBeenPwned

#### Token Management

- **Access Tokens**: JWT, HS256, 30-minute expiry
- **Refresh Tokens**: JWT, HS256, 30-day expiry, rotating
- **Token Storage**: HTTP-only cookies (web), encrypted storage (client)
- **Revocation**: Immediate on logout, password change, device revocation

#### Microsoft Account Requirement

- Cloud sync is only available to accounts created through Microsoft/Minecraft login.
- The launcher sends the short-lived Minecraft access token to `/api/v1/auth/microsoft`; the backend verifies it against `api.minecraftservices.com` and never stores it.
- Email/password accounts receive `403 Forbidden` from the instance, sync and blob endpoints.

#### Session Management

- **Concurrent Sessions**: Unlimited (configurable per account)
- **Device Registration**: Required for sync access
- **Heartbeat**: Every 5 minutes to maintain online status
- **Auto-expiry**: 30 days of inactivity = offline

### Transport Security

#### TLS Configuration

- **Minimum Version**: TLS 1.2 (TLS 1.3 preferred)
- **Cipher Suites**: Modern, AEAD-only (AES-GCM, ChaCha20-Poly1305)
- **Certificate**: Valid CA-signed, 2048-bit RSA or ECDSA P-256
- **HSTS**: Enabled with 1-year max-age, includeSubDomains
- **Certificate Pinning**: Client-side for production builds

#### API Security

- **Rate Limiting**: 100 req/min general, 10 req/min auth
- **CORS**: Restricted to known origins
- **Input Validation**: Strict Pydantic models, size limits
- **Output Encoding**: JSON-only responses, no HTML

### Data Protection

#### At Rest

- **Database**: PostgreSQL with pgcrypto for sensitive fields
- **File Storage**: MinIO with server-side encryption (SSE-S3)
- **Backups**: Encrypted with AES-256-GCM
- **Secrets**: Environment variables, never in code/repo

#### In Transit

- **All API Calls**: TLS 1.2+
- **Blob Transfers**: Presigned HTTPS URLs (MinIO)
- **Inter-service**: mTLS (future)

#### Client-Side

- **Credential Storage**: OS keychain (libsecret/Keychain/Credential Manager)
- **Token Storage**: Encrypted with device-specific key
- **Cache Encryption**: Optional, per-instance

### End-to-End Encryption (Planned)

#### Architecture

- **Per-Instance Keys**: Generated on first sync
- **Key Derivation**: PBKDF2 from user password + salt
- **Key Exchange**: Device pairing via QR code / numeric code
- **Recovery**: Shamir's Secret Sharing (3-of-5) for account recovery

#### Implementation

- **Algorithm**: XChaCha20-Poly1305 (AEAD)
- **Key Rotation**: Annual, with re-encryption
- **Metadata**: Unencrypted (filenames, sizes, timestamps)
- **Content**: Fully encrypted (file contents only)

### File Integrity

#### Checksums

- **Algorithm**: SHA-256 (primary), BLAKE3 (optional, faster)
- **Scope**: Every file in manifest
- **Verification**: On download, on validation, on repair
- **Manifest Hash**: SHA-256 of canonical JSON manifest

#### Validation Modes

1. **Quick**: Size + mtime only (fast, for background)
2. **Standard**: Size + mtime + sample checksums (100 files)
3. **Full**: Every file SHA-256 (manual, repair)

### Secure Coding Practices

#### Input Validation

- All API inputs validated with Pydantic
- File paths normalized, traversal prevented
- Size limits on all uploads (10GB max file, 100MB chunk)
- Regex validation for IDs, emails, tokens

#### Output Encoding

- JSON-only API responses
- No user input in logs without sanitization
- Structured logging with field filtering

#### Dependency Management

- `pip-audit` in CI/CD
- Automated dependency updates (Renovate configuration present)
- Minimum versions pinned in requirements.txt

### Incident Response

#### Detection

- Failed login monitoring (alerting on >5/hour)
- Anomalous sync patterns (large downloads, new devices)
- Database audit logging (pgAudit)
- WAF logs (if deployed)

#### Response Plan

1. **Contain**: Revoke tokens, disable API keys, block IPs
2. **Assess**: Determine scope, data accessed
3. **Notify**: Users affected, authorities if required
4. **Recover**: Rotate secrets, restore from backup
5. **Postmortem**: Root cause, prevention

### Compliance

#### GDPR

- **Data Minimization**: Only sync necessary files
- **Right to Access**: API to export all user data (planned)
- **Right to Erasure**: Account deletion removes all data (planned)
- **Data Portability**: JSON export of all user data (planned)
- **DPIA**: Not yet performed

#### SOC 2 (Planned)

- **Security**: Access controls, encryption, monitoring
- **Availability**: 99.9% uptime SLA, multi-AZ
- **Confidentiality**: E2E encryption, access logging

### Secure Development Lifecycle

#### Code Review

- Required for all changes
- Security checklist for auth/crypto changes
- Static analysis (CodeQL, bandit, clippy)

#### Testing

- Unit tests for all security functions
- Integration tests for auth flows
- Fuzzing for parsers (manifest, config)
- Penetration testing annually

#### Deployment

- Signed releases (cosign/GPG)
- SBOM generation (Syft)
- Vulnerability scanning (Grype, Trivy)
- Staging environment mirrors production

## Security Checklist for Contributors

- [ ] No secrets in code (API keys, passwords, tokens)
- [ ] All inputs validated server-side
- [ ] No SQL injection (use parameterized queries)
- [ ] No XSS (JSON API, no HTML rendering)
- [ ] No path traversal (normalize paths, check boundaries)
- [ ] Crypto uses approved libraries (cryptography, pyca)
- [ ] Tokens have appropriate expiry and scope
- [ ] Errors don't leak sensitive information
- [ ] Logging doesn't include PII/secrets
- [ ] Dependencies scanned for vulnerabilities

## Reporting Security Issues

Email: <security@teslalauncher.com>

Include:

- Description of vulnerability
- Steps to reproduce
- Potential impact
- Suggested fix (if any)

We aim to respond within 48 hours and patch critical issues within 7 days.

---

*Document Version: 1.0*
*Last Updated: 2026-12-02*
