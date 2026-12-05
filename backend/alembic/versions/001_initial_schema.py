"""
Initial database schema for TeslaLauncher.

Revision ID: 001
Revises: 
Create Date: 2026-12-02
"""
from alembic import op
import sqlalchemy as sa
from sqlalchemy.dialects import postgresql

# revision identifiers, used by Alembic.
revision = '001'
down_revision = None
branch_labels = None
depends_on = None


def upgrade() -> None:
    # Create accounts table
    op.create_table(
        'accounts',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('uuid', sa.String(length=36), nullable=False),
        sa.Column('email', sa.String(length=255), nullable=False),
        sa.Column('password_hash', sa.String(length=255), nullable=False),
        sa.Column('email_verified', sa.Boolean(), nullable=False, default=False),
        sa.Column('verification_token', sa.String(length=255), nullable=True),
        sa.Column('verification_token_expires', sa.DateTime(), nullable=True),
        sa.Column('reset_token', sa.String(length=255), nullable=True),
        sa.Column('reset_token_expires', sa.DateTime(), nullable=True),
        sa.Column('created_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('updated_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('last_login', sa.DateTime(), nullable=True),
        sa.PrimaryKeyConstraint('id'),
        sa.UniqueConstraint('email'),
        sa.UniqueConstraint('uuid'),
    )
    op.create_index('ix_accounts_email', 'accounts', ['email'])
    op.create_index('ix_accounts_uuid', 'accounts', ['uuid'])

    # Create devices table
    op.create_table(
        'devices',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('uuid', sa.String(length=36), nullable=False),
        sa.Column('account_id', sa.Integer(), nullable=False),
        sa.Column('name', sa.String(length=100), nullable=False),
        sa.Column('platform', sa.String(length=50), nullable=False),
        sa.Column('launcher_version', sa.String(length=50), nullable=False),
        sa.Column('status', sa.Enum('online', 'offline', 'revoked', name='devicestatus'), nullable=False, default='offline'),
        sa.Column('last_sync', sa.DateTime(), nullable=True),
        sa.Column('last_active', sa.DateTime(), nullable=True),
        sa.Column('push_token', sa.String(length=500), nullable=True),
        sa.Column('created_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('updated_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.PrimaryKeyConstraint('id'),
        sa.ForeignKeyConstraint(['account_id'], ['accounts.id'], ondelete='CASCADE'),
        sa.UniqueConstraint('uuid'),
    )
    op.create_index('ix_devices_account_id', 'devices', ['account_id'])
    op.create_index('ix_devices_uuid', 'devices', ['uuid'])
    op.create_index('ix_devices_status', 'devices', ['status'])

    # Create instances table
    op.create_table(
        'instances',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('uuid', sa.String(length=36), nullable=False),
        sa.Column('tesla_instance_id', sa.String(length=64), nullable=False),
        sa.Column('account_id', sa.Integer(), nullable=False),
        sa.Column('name', sa.String(length=200), nullable=False),
        sa.Column('icon_key', sa.String(length=100), nullable=True),
        sa.Column('latest_revision', sa.Integer(), nullable=False, default=0),
        sa.Column('storage_bytes', sa.BigInteger(), nullable=False, default=0),
        sa.Column('created_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('updated_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('deleted_at', sa.DateTime(), nullable=True),
        sa.PrimaryKeyConstraint('id'),
        sa.ForeignKeyConstraint(['account_id'], ['accounts.id'], ondelete='CASCADE'),
        sa.UniqueConstraint('tesla_instance_id'),
        sa.UniqueConstraint('uuid'),
    )
    op.create_index('ix_instances_account_id', 'instances', ['account_id'])
    op.create_index('ix_instances_tesla_instance_id', 'instances', ['tesla_instance_id'])
    op.create_index('ix_instances_uuid', 'instances', ['uuid'])

    # Create instance_revisions table
    op.create_table(
        'instance_revisions',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('instance_id', sa.Integer(), nullable=False),
        sa.Column('revision', sa.Integer(), nullable=False),
        sa.Column('manifest_hash', sa.String(length=64), nullable=False),
        sa.Column('created_by_device_id', sa.Integer(), nullable=False),
        sa.Column('file_count', sa.Integer(), nullable=False, default=0),
        sa.Column('total_bytes', sa.BigInteger(), nullable=False, default=0),
        sa.Column('created_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('description', sa.Text(), nullable=True),
        sa.PrimaryKeyConstraint('id'),
        sa.ForeignKeyConstraint(['instance_id'], ['instances.id'], ondelete='CASCADE'),
        sa.ForeignKeyConstraint(['created_by_device_id'], ['devices.id']),
        sa.UniqueConstraint('instance_id', 'revision', name='uq_instance_revision'),
    )
    op.create_index('ix_instance_revisions_instance_id', 'instance_revisions', ['instance_id'])
    op.create_index('ix_instance_revisions_revision', 'instance_revisions', ['revision'])

    # Create blobs table (content-addressed storage)
    op.create_table(
        'blobs',
        sa.Column('hash', sa.String(length=64), nullable=False),
        sa.Column('size', sa.BigInteger(), nullable=False),
        sa.Column('ref_count', sa.Integer(), nullable=False, default=1),
        sa.Column('storage_path', sa.String(length=500), nullable=False),
        sa.Column('created_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('last_accessed', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.PrimaryKeyConstraint('hash'),
    )
    op.create_index('ix_blobs_hash', 'blobs', ['hash'])
    op.create_index('ix_blobs_ref_count', 'blobs', ['ref_count'])

    # Create sync_sessions table
    op.create_table(
        'sync_sessions',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('uuid', sa.String(length=36), nullable=False),
        sa.Column('instance_id', sa.Integer(), nullable=False),
        sa.Column('device_id', sa.Integer(), nullable=False),
        sa.Column('status', sa.Enum('pending', 'running', 'paused', 'completed', 'failed', 'cancelled', name='syncstatus'), nullable=False, default='pending'),
        sa.Column('baseline_revision', sa.Integer(), nullable=False, default=0),
        sa.Column('target_revision', sa.Integer(), nullable=False, default=0),
        sa.Column('files_uploaded', sa.Integer(), nullable=False, default=0),
        sa.Column('files_downloaded', sa.Integer(), nullable=False, default=0),
        sa.Column('files_deleted', sa.Integer(), nullable=False, default=0),
        sa.Column('bytes_uploaded', sa.BigInteger(), nullable=False, default=0),
        sa.Column('bytes_downloaded', sa.BigInteger(), nullable=False, default=0),
        sa.Column('error_message', sa.Text(), nullable=True),
        sa.Column('started_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('completed_at', sa.DateTime(), nullable=True),
        sa.Column('created_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.PrimaryKeyConstraint('id'),
        sa.ForeignKeyConstraint(['instance_id'], ['instances.id'], ondelete='CASCADE'),
        sa.ForeignKeyConstraint(['device_id'], ['devices.id'], ondelete='CASCADE'),
        sa.UniqueConstraint('uuid'),
    )
    op.create_index('ix_sync_sessions_instance_id', 'sync_sessions', ['instance_id'])
    op.create_index('ix_sync_sessions_device_id', 'sync_sessions', ['device_id'])
    op.create_index('ix_sync_sessions_status', 'sync_sessions', ['status'])
    op.create_index('ix_sync_sessions_uuid', 'sync_sessions', ['uuid'])

    # Create playtime_sessions table
    op.create_table(
        'playtime_sessions',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('uuid', sa.String(length=36), nullable=False),
        sa.Column('instance_id', sa.Integer(), nullable=False),
        sa.Column('device_id', sa.Integer(), nullable=False),
        sa.Column('start_time', sa.DateTime(), nullable=False),
        sa.Column('end_time', sa.DateTime(), nullable=True),
        sa.Column('duration_ms', sa.BigInteger(), nullable=True),
        sa.Column('synced_at', sa.DateTime(), nullable=False, default=sa.func.now()),
        sa.Column('is_active', sa.Boolean(), nullable=False, default=True),
        sa.PrimaryKeyConstraint('id'),
        sa.ForeignKeyConstraint(['instance_id'], ['instances.id'], ondelete='CASCADE'),
        sa.ForeignKeyConstraint(['device_id'], ['devices.id'], ondelete='CASCADE'),
        sa.UniqueConstraint('uuid'),
    )
    op.create_index('ix_playtime_sessions_instance_id', 'playtime_sessions', ['instance_id'])
    op.create_index('ix_playtime_sessions_device_id', 'playtime_sessions', ['device_id'])
    op.create_index('ix_playtime_sessions_start_time', 'playtime_sessions', ['start_time'])
    op.create_index('ix_playtime_sessions_uuid', 'playtime_sessions', ['uuid'])


def downgrade() -> None:
    # Drop tables in reverse order
    op.drop_table('playtime_sessions')
    op.drop_table('sync_sessions')
    op.drop_table('blobs')
    op.drop_table('instance_revisions')
    op.drop_table('instances')
    op.drop_table('devices')
    op.drop_table('accounts')

    # Drop enums
    op.execute("DROP TYPE IF EXISTS devicestatus")
    op.execute("DROP TYPE IF EXISTS syncstatus")