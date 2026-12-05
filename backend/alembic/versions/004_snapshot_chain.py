"""
Snapshot chain: parent lineage, generation counters and immutable snapshot
UUIDs for instance revisions (manifest protocol v2).

Revision ID: 004
Revises: 003
Create Date: 2026-12-05
"""
from alembic import op
import sqlalchemy as sa

# revision identifiers, used by Alembic.
revision = '004'
down_revision = '003'
branch_labels = None
depends_on = None


def upgrade() -> None:
    with op.batch_alter_table('instance_revisions') as batch_op:
        batch_op.add_column(sa.Column('snapshot_uuid', sa.String(36), nullable=True))
        batch_op.add_column(sa.Column('parent_revision', sa.Integer(), nullable=True))
        batch_op.add_column(sa.Column('generation', sa.Integer(), nullable=False, server_default='1'))

    # Backfill snapshot_uuid for rows created before v2, and derive a
    # generation chain from the existing revision numbers.
    conn = op.get_bind()
    conn.execute(sa.text(
        "UPDATE instance_revisions SET snapshot_uuid = hex(randomblob(4)) || '-' "
        "|| hex(randomblob(2)) || '-4' || substr(hex(randomblob(2)),2) || '-' "
        "|| substr('89ab', abs(random()) % 4 + 1, 1) || substr(hex(randomblob(2)),2) || '-' "
        "|| hex(randomblob(6)) "
        "WHERE snapshot_uuid IS NULL"
    ))
    conn.execute(sa.text("UPDATE instance_revisions SET generation = revision + 1 WHERE generation IS NULL OR generation < 1"))

    with op.batch_alter_table('instance_revisions') as batch_op:
        batch_op.create_unique_constraint('uq_instance_revision_snapshot', ['snapshot_uuid'])
        batch_op.create_index('ix_instance_revisions_snapshot_uuid', ['snapshot_uuid'])


def downgrade() -> None:
    with op.batch_alter_table('instance_revisions') as batch_op:
        batch_op.drop_index('ix_instance_revisions_snapshot_uuid')
        batch_op.drop_constraint('uq_instance_revision_snapshot', type_='unique')
        batch_op.drop_column('generation')
        batch_op.drop_column('parent_revision')
        batch_op.drop_column('snapshot_uuid')
