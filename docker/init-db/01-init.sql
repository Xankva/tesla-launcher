-- TeslaLauncher Database Initialization
-- This script runs on first PostgreSQL container startup

-- Enable required extensions
CREATE EXTENSION IF NOT EXISTS "uuid-ossp";
CREATE EXTENSION IF NOT EXISTS "pgcrypto";

-- Set timezone
SET TIMEZONE = 'UTC';

-- Create indexes for better performance (these will be created by SQLAlchemy but we can add them here too)
-- The actual tables are created by SQLAlchemy models on application startup

-- Grant permissions
GRANT ALL PRIVILEGES ON DATABASE teslalauncher TO teslalauncher;
GRANT ALL PRIVILEGES ON ALL TABLES IN SCHEMA public TO teslalauncher;
GRANT ALL PRIVILEGES ON ALL SEQUENCES IN SCHEMA public TO teslalauncher;
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT ALL ON TABLES TO teslalauncher;
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT ALL ON SEQUENCES TO teslalauncher;