"""
Database connection and session management for TeslaLauncher backend.

Locally this uses SQLAlchemy with SQLite (or PostgreSQL). Inside a Cloudflare
Python Worker it uses the D1 binding through the ``sqlalchemy-cloudflare-d1``
dialect. Engines are created lazily because Worker bindings only exist while a
request is being served.
"""
import logging
import threading

from sqlalchemy import create_engine as create_sync_engine
from sqlalchemy.orm import DeclarativeBase, Session, sessionmaker

from core.config import settings
from core.worker_runtime import get_binding, is_worker_runtime

logger = logging.getLogger(__name__)


class Base(DeclarativeBase):
    """Base class for all database models."""

    pass


_engine = None
_session_factory = None
_tables_ready = False
_lock = threading.Lock()


def _create_local_engine():
    db_url = settings.DATABASE_URL
    if settings.is_sqlite:
        # SQLite specific settings - use sync engine with pysqlite (not aiosqlite)
        return create_sync_engine(
            db_url.replace("sqlite+aiosqlite://", "sqlite://"),
            echo=(settings.LOG_LEVEL == "DEBUG"),
            connect_args={"check_same_thread": False},
        )
    # PostgreSQL (e.g. Neon on Render): the whole API uses synchronous
    # SQLAlchemy sessions, so use a synchronous driver (psycopg2).
    if db_url.startswith("postgresql://"):
        db_url = "postgresql+psycopg2://" + db_url[len("postgresql://"):]
    return create_sync_engine(
        db_url,
        echo=(settings.LOG_LEVEL == "DEBUG"),
        pool_pre_ping=True,
        pool_size=5,
        max_overflow=10,
    )


def _create_local_session_factory(engine):
    return sessionmaker(bind=engine, class_=Session, expire_on_commit=False, autoflush=False)


def _patch_d1_enum_binding():
    """Make the D1 dialect store enum *names*, like SQLite does.

    sqlalchemy-cloudflare-d1's D1Enum converts enum members with
    ``str(value.value)`` on bind ("online"), while its result processor
    (standard SQLAlchemy Enum) reconstructs members from their *names*
    ("ONLINE"), so any enum column fails to load. The local SQLite database
    stores names, so writing names keeps both deployments compatible.
    """
    import enum

    from sqlalchemy_cloudflare_d1 import dialect as d1_dialect

    def bind_processor(self, dialect):
        def process(value):
            if value is None:
                return None
            if isinstance(value, enum.Enum):
                return value.name
            return str(value)

        return process

    d1_dialect.D1Enum.bind_processor = bind_processor


def _create_worker_engine():
    binding = get_binding("DB")
    if binding is None:
        raise RuntimeError("Cloudflare D1 binding 'DB' is not available for this request")
    from sqlalchemy_cloudflare_d1 import create_engine_from_binding

    _patch_d1_enum_binding()
    return create_engine_from_binding(binding)


def get_engine():
    """Return the process/isolate engine, creating it on first use."""
    global _engine
    if _engine is None:
        with _lock:
            if _engine is None:
                _engine = _create_worker_engine() if is_worker_runtime() else _create_local_engine()
    return _engine


def get_session_factory():
    global _session_factory
    if _session_factory is None:
        with _lock:
            if _session_factory is None:
                engine = get_engine()
                if is_worker_runtime():
                    _session_factory = sessionmaker(
                        bind=engine, class_=Session, expire_on_commit=False, autoflush=False
                    )
                else:
                    _session_factory = _create_local_session_factory(engine)
    return _session_factory


def init_db():
    """Create tables once. In a Worker this is deferred to the first request."""
    global _tables_ready
    if _tables_ready:
        return
    if is_worker_runtime() and get_binding("DB") is None:
        return  # lifespan runs without request bindings; retry on first request
    from models import (  # noqa: F401
        Account,
        Blob,
        Device,
        Instance,
        InstanceRevision,
        PlaytimeSession,
        SyncSession,
    )

    Base.metadata.create_all(bind=get_engine())
    _tables_ready = True
    logger.info("Database tables created/verified")


def close_db():
    """Close database connections (no-op in Workers: the isolate owns them)."""
    global _engine, _session_factory
    if is_worker_runtime():
        return
    if _engine is not None:
        _engine.dispose()
        _engine = None
        _session_factory = None
    logger.info("Database connections closed")


def get_db():
    """Dependency for getting database session."""
    # The D1 schema is applied at deploy time (schema.d1.sql), so no per-request
    # create_all: it costs CPU on every cold isolate.
    db = get_session_factory()()
    try:
        yield db
        db.commit()
    except Exception:
        try:
            db.rollback()
        except Exception:  # D1 has no transactional rollback
            pass
        raise
    finally:
        db.close()
