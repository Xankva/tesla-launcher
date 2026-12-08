"""
Refresh-token sessions, stable device installation identity, and
account-scoped cloud instance IDs.

Revision ID: 005
Revises: 004
Create Date: 2026-12-07
"""
from alembic import op
import sqlalchemy as sa

# revision identifiers, used by Alembic.
revision = '005'
down_revision = '004'
branch_labels = None
depends_on = None


def upgrade() -> None:
    # --- refresh token sessions (rotation / reuse detection / revocation) ---
    op.create_table(
        'refresh_sessions',
        sa.Column('id', sa.Integer(), autoincrement=True, nullable=False),
        sa.Column('jti', sa.String(length=64), nullable=False),
        sa.Column('family_id', sa.String(length=36), nullable=False),
        sa.Column('account_id', sa.Integer(), nullable=False),
        sa.Column('expires_at', sa.DateTime(), nullable=False),
        sa.Column('created_at', sa.DateTime(), nullable=True),
        sa.Column('last_used_at', sa.DateTime(), nullable=True),
        sa.Column('revoked_at', sa.DateTime(), nullable=True),
        sa.Column('replaced_by_jti', sa.String(length=64), nullable=True),
        sa.ForeignKeyConstraint(['account_id'], ['accounts.id'], ondelete='CASCADE'),
        sa.PrimaryKeyConstraint('id'),
    )
    op.create_index('ix_refresh_sessions_jti', 'refresh_sessions', ['jti'], unique=True)
    op.create_index('ix_refresh_sessions_family_id', 'refresh_sessions', ['family_id'])
    op.create_index('ix_refresh_sessions_account_id', 'refresh_sessions', ['account_id'])

    # --- stable installation identity per device ---
    bind = op.get_bind()
    if bind.dialect.name == 'sqlite':
        with op.batch_alter_table('devices') as batch_op:
            batch_op.add_column(sa.Column('installation_id', sa.String(length=64), nullable=True))
            batch_op.create_index('ix_devices_installation_id', ['installation_id'])
            batch_op.create_unique_constraint(
                'uq_device_account_installation', ['account_id', 'installation_id'])
    else:
        op.add_column('devices', sa.Column('installation_id', sa.String(length=64), nullable=True))
        op.create_index('ix_devices_installation_id', 'devices', ['installation_id'])
        op.create_unique_constraint(
            'uq_device_account_installation', 'devices', ['account_id', 'installation_id'])

    # --- instance tesla IDs are unique per account, not globally ---
    if bind.dialect.name == 'sqlite':
        naming_convention = {
            "uq": "uq_%(table_name)s_%(column_0_name)s",
        }
        with op.batch_alter_table('instances', naming_convention=naming_convention) as batch_op:
            batch_op.drop_constraint('uq_instances_tesla_instance_id', type_='unique')
            batch_op.create_unique_constraint(
                'uq_instance_account_tesla', ['account_id', 'tesla_instance_id'])
    else:
        op.drop_constraint('instances_tesla_instance_id_key', 'instances', type_='unique')
        op.create_unique_constraint(
            'uq_instance_account_tesla', 'instances', ['account_id', 'tesla_instance_id'])


def downgrade() -> None:
    # Note: restoring the global unique constraint on tesla_instance_id fails
    # if two accounts already use the same ID (which this migration allows).
    # Such duplicates must be removed before downgrading.
    bind = op.get_bind()
    if bind.dialect.name == 'sqlite':
        naming_convention = {
            "uq": "uq_%(table_name)s_%(column_0_name)s",
        }
        with op.batch_alter_table('instances', naming_convention=naming_convention) as batch_op:
            batch_op.drop_constraint('uq_instance_account_tesla', type_='unique')
            batch_op.create_unique_constraint(
                'uq_instances_tesla_instance_id', ['tesla_instance_id'])

        with op.batch_alter_table('devices') as batch_op:
            batch_op.drop_constraint('uq_device_account_installation', type_='unique')
            batch_op.drop_index('ix_devices_installation_id')
            batch_op.drop_column('installation_id')
    else:
        op.drop_constraint('uq_instance_account_tesla', 'instances', type_='unique')
        op.create_unique_constraint(
            'instances_tesla_instance_id_key', 'instances', ['tesla_instance_id'])

        op.drop_constraint('uq_device_account_installation', 'devices', type_='unique')
        op.drop_index('ix_devices_installation_id', table_name='devices')
        op.drop_column('devices', 'installation_id')

    op.drop_index('ix_refresh_sessions_account_id', table_name='refresh_sessions')
    op.drop_index('ix_refresh_sessions_family_id', table_name='refresh_sessions')
    op.drop_index('ix_refresh_sessions_jti', table_name='refresh_sessions')
    op.drop_table('refresh_sessions')
