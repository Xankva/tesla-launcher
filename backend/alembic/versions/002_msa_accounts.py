"""Add Microsoft/Minecraft identity fields to accounts.

Revision ID: 002
Revises: 001
Create Date: 2026-12-03
"""
from alembic import op
import sqlalchemy as sa

# revision identifiers, used by Alembic.
revision = '002'
down_revision = '001'
branch_labels = None
depends_on = None


def upgrade() -> None:
    with op.batch_alter_table('accounts') as batch_op:
        batch_op.add_column(
            sa.Column('auth_provider', sa.String(length=32), nullable=False, server_default='email')
        )
        batch_op.add_column(
            sa.Column('msa_uuid', sa.String(length=64), nullable=True)
        )
        batch_op.add_column(
            sa.Column('player_name', sa.String(length=64), nullable=True)
        )
        batch_op.create_index('ix_accounts_auth_provider', ['auth_provider'])
        batch_op.create_index('ix_accounts_msa_uuid', ['msa_uuid'], unique=True)


def downgrade() -> None:
    with op.batch_alter_table('accounts') as batch_op:
        batch_op.drop_index('ix_accounts_msa_uuid')
        batch_op.drop_index('ix_accounts_auth_provider')
        batch_op.drop_column('player_name')
        batch_op.drop_column('msa_uuid')
        batch_op.drop_column('auth_provider')
