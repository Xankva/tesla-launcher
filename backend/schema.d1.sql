-- D1 schema for TeslaLauncher backend (generated from SQLAlchemy models)

CREATE TABLE IF NOT EXISTS accounts (
	id INTEGER NOT NULL, 
	uuid VARCHAR(36), 
	email VARCHAR(255), 
	password_hash VARCHAR(255), 
	auth_provider VARCHAR(32) NOT NULL, 
	msa_uuid VARCHAR(64), 
	player_name VARCHAR(64), 
	email_verified BOOLEAN, 
	verification_token VARCHAR(255), 
	verification_token_expires DATETIME, 
	reset_token VARCHAR(255), 
	reset_token_expires DATETIME, 
	created_at DATETIME, 
	updated_at DATETIME, 
	last_login DATETIME, 
	PRIMARY KEY (id)
);

CREATE UNIQUE INDEX ix_accounts_msa_uuid ON accounts (msa_uuid);

CREATE INDEX IF NOT EXISTS ix_accounts_auth_provider ON accounts (auth_provider);

CREATE UNIQUE INDEX ix_accounts_email ON accounts (email);

CREATE UNIQUE INDEX ix_accounts_uuid ON accounts (uuid);

CREATE TABLE IF NOT EXISTS blobs (
	hash VARCHAR(64) NOT NULL, 
	size BIGINT, 
	ref_count INTEGER, 
	storage_path VARCHAR(500), 
	created_at DATETIME, 
	last_accessed DATETIME, 
	PRIMARY KEY (hash)
);

CREATE INDEX IF NOT EXISTS ix_blobs_ref_count ON blobs (ref_count);

CREATE TABLE IF NOT EXISTS devices (
	id INTEGER NOT NULL, 
	uuid VARCHAR(36), 
	account_id INTEGER, 
	installation_id VARCHAR(64), 
	name VARCHAR(100), 
	platform VARCHAR(50), 
	launcher_version VARCHAR(50), 
	status VARCHAR(7), 
	last_sync DATETIME, 
	last_active DATETIME, 
	push_token VARCHAR(500), 
	created_at DATETIME, 
	updated_at DATETIME, 
	PRIMARY KEY (id), 
	FOREIGN KEY(account_id) REFERENCES accounts (id) ON DELETE CASCADE
);

CREATE UNIQUE INDEX ix_devices_uuid ON devices (uuid);

CREATE UNIQUE INDEX uq_device_account_installation ON devices (account_id, installation_id);

CREATE INDEX IF NOT EXISTS ix_devices_installation_id ON devices (installation_id);

CREATE INDEX IF NOT EXISTS ix_devices_status ON devices (status);

CREATE INDEX IF NOT EXISTS ix_devices_account_id ON devices (account_id);

CREATE TABLE IF NOT EXISTS instances (
	id INTEGER NOT NULL, 
	uuid VARCHAR(36), 
	tesla_instance_id VARCHAR(64), 
	account_id INTEGER, 
	name VARCHAR(200), 
	icon_key VARCHAR(100), 
	latest_revision INTEGER, 
	storage_bytes BIGINT, 
	created_at DATETIME, 
	updated_at DATETIME, 
	deleted_at DATETIME, 
	PRIMARY KEY (id), 
	FOREIGN KEY(account_id) REFERENCES accounts (id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS ix_instances_account_id ON instances (account_id);

CREATE UNIQUE INDEX ix_instances_uuid ON instances (uuid);

CREATE INDEX IF NOT EXISTS ix_instances_tesla_instance_id ON instances (tesla_instance_id);

CREATE UNIQUE INDEX uq_instance_account_tesla ON instances (account_id, tesla_instance_id);

CREATE TABLE IF NOT EXISTS instance_revisions (
	id INTEGER NOT NULL, 
	instance_id INTEGER, 
	revision INTEGER, 
	snapshot_uuid VARCHAR(36), 
	parent_revision INTEGER, 
	generation INTEGER, 
	manifest_hash VARCHAR(64), 
	created_by_device_id INTEGER, 
	file_count INTEGER, 
	total_bytes BIGINT, 
	created_at DATETIME, 
	description TEXT, 
	PRIMARY KEY (id), 
	CONSTRAINT uq_instance_revision UNIQUE (instance_id, revision), 
	FOREIGN KEY(instance_id) REFERENCES instances (id) ON DELETE CASCADE, 
	FOREIGN KEY(created_by_device_id) REFERENCES devices (id)
);

CREATE INDEX IF NOT EXISTS ix_instance_revisions_revision ON instance_revisions (revision);

CREATE INDEX IF NOT EXISTS ix_instance_revisions_instance_id ON instance_revisions (instance_id);

CREATE UNIQUE INDEX ix_instance_revisions_snapshot_uuid ON instance_revisions (snapshot_uuid);

CREATE TABLE IF NOT EXISTS playtime_sessions (
	id INTEGER NOT NULL, 
	uuid VARCHAR(36), 
	instance_id INTEGER, 
	device_id INTEGER, 
	start_time DATETIME, 
	end_time DATETIME, 
	duration_ms BIGINT, 
	synced_at DATETIME, 
	is_active BOOLEAN, 
	PRIMARY KEY (id), 
	CONSTRAINT uq_playtime_session UNIQUE (instance_id, device_id, start_time), 
	FOREIGN KEY(instance_id) REFERENCES instances (id) ON DELETE CASCADE, 
	FOREIGN KEY(device_id) REFERENCES devices (id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS ix_playtime_sessions_device_id ON playtime_sessions (device_id);

CREATE INDEX IF NOT EXISTS ix_playtime_sessions_start_time ON playtime_sessions (start_time);

CREATE INDEX IF NOT EXISTS ix_playtime_sessions_instance_id ON playtime_sessions (instance_id);

CREATE UNIQUE INDEX ix_playtime_sessions_uuid ON playtime_sessions (uuid);

CREATE TABLE IF NOT EXISTS sync_sessions (
	id INTEGER NOT NULL, 
	uuid VARCHAR(36), 
	instance_id INTEGER, 
	device_id INTEGER, 
	status VARCHAR(9), 
	baseline_revision INTEGER, 
	target_revision INTEGER, 
	files_uploaded INTEGER, 
	files_downloaded INTEGER, 
	files_deleted INTEGER, 
	bytes_uploaded BIGINT, 
	bytes_downloaded BIGINT, 
	error_message TEXT, 
	started_at DATETIME, 
	completed_at DATETIME, 
	created_at DATETIME, 
	PRIMARY KEY (id), 
	FOREIGN KEY(instance_id) REFERENCES instances (id) ON DELETE CASCADE, 
	FOREIGN KEY(device_id) REFERENCES devices (id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS ix_sync_sessions_device_id ON sync_sessions (device_id);

CREATE UNIQUE INDEX ix_sync_sessions_uuid ON sync_sessions (uuid);

CREATE INDEX IF NOT EXISTS ix_sync_sessions_instance_id ON sync_sessions (instance_id);

CREATE INDEX IF NOT EXISTS ix_sync_sessions_status ON sync_sessions (status);

CREATE TABLE IF NOT EXISTS refresh_sessions (
	id INTEGER NOT NULL, 
	jti VARCHAR(64) NOT NULL, 
	family_id VARCHAR(36) NOT NULL, 
	account_id INTEGER NOT NULL, 
	expires_at DATETIME NOT NULL, 
	created_at DATETIME, 
	last_used_at DATETIME, 
	revoked_at DATETIME, 
	replaced_by_jti VARCHAR(64), 
	PRIMARY KEY (id), 
	FOREIGN KEY(account_id) REFERENCES accounts (id) ON DELETE CASCADE
);

CREATE UNIQUE INDEX ix_refresh_sessions_jti ON refresh_sessions (jti);

CREATE INDEX IF NOT EXISTS ix_refresh_sessions_family_id ON refresh_sessions (family_id);

CREATE INDEX IF NOT EXISTS ix_refresh_sessions_account_id ON refresh_sessions (account_id);
