"""
Add unique constraint for playtime session deduplication.

Revision ID: 003
Revises: 002
Create Date: 2026-12-03
"""
from alembic import op
import sqlalchemy as sa

# revision identifiers, used by Alembic.
revision = '003'
down_revision = '002'
branch_labels = None
depends_on = None


def upgrade() -> None:
    # Add unique constraint for playtime deduplication
    # Use batch mode for SQLite compatibility
    with op.batch_alter_table('playtime_sessions') as batch_op:
        batch_op.create_unique_constraint(
            'uq_playtime_session',
            ['instance_id', 'device_id', 'start_time']
        )


def downgrade() -> None:
    # Use batch mode for SQLite compatibility
    with op.batch_alter_table('playtime_sessions') as batch_op:
        batch_op.drop_constraint('uq_playtime_session', type_='unique')