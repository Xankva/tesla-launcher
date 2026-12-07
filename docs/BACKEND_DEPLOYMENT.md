# TeslaLauncher Backend Deployment Guide

## Overview

This guide covers deploying the TeslaLauncher backend API, database, and storage services.

## Architecture

```text
┌─────────────┐     ┌─────────────┐     ┌─────────────┐
│   Client    │────▶│    Nginx    │────▶│  FastAPI    │
│ (Launcher)  │     │  (Proxy)    │     │   (API)     │
└─────────────┘     └─────────────┘     └──────┬──────┘
                                               │
                    ┌─────────────┐             │
                    │  PostgreSQL │◀────────────┤
                    │  (Database) │             │
                    └─────────────┘             │
                                               │
                    ┌─────────────┐             │
                    │    MinIO    │◀────────────┘
                    │  (Storage)  │
                    └─────────────┘
```

## Prerequisites

- Docker 24+ and Docker Compose 2+
- Domain name with DNS configured
- SSL certificates (Let's Encrypt recommended)
- 4GB+ RAM, 2+ CPU cores
- 50GB+ disk space (depends on user data)

## Quick Start (Development)

```bash
cd docker
cp .env.example .env
# Edit .env with your settings
docker-compose up -d
```

Access:

- API: <http://localhost:8000>
- API Docs: <http://localhost:8000/docs>
- MinIO Console: <http://localhost:9001>

## Production Deployment

### 1. Server Setup

```bash
# Update system
sudo apt update && sudo apt upgrade -y

# Install Docker
curl -fsSL https://get.docker.com | sudo sh
sudo usermod -aG docker $USER
newgrp docker

# Install Docker Compose
sudo curl -L "https://github.com/docker/compose/releases/latest/download/docker-compose-$(uname -s)-$(uname -m)" -o /usr/local/bin/docker-compose
sudo chmod +x /usr/local/bin/docker-compose
```

### 2. Configuration

```bash
cd /opt/teslalauncher
git clone https://github.com/TeslaLauncher/TeslaLauncher.git .
cd docker

# Generate secure secrets
cat > .env <<EOF
# Database
DB_PASSWORD=$(openssl rand -base64 32)

# MinIO
MINIO_ROOT_USER=teslalauncher
MINIO_ROOT_PASSWORD=$(openssl rand -base64 32)

# JWT
JWT_SECRET=$(openssl rand -base64 64)

# Domain
DOMAIN=teslalauncher-api.onrender.com
EOF
```

### 3. SSL Certificates

If you terminate TLS yourself (not using a provider like Render), use your certificate files under `docker/certs/` as before. For a Render-hosted backend, TLS is handled by Render; in that case you normally do not need Let’s Encrypt on your own server for that hostname.

### 4. Nginx Configuration

If you run nginx in front of the API, set `server_name` to your public API hostname (for example `teslalauncher-api.onrender.com` only if nginx is on that origin; often Render gives you the hostname and you proxy accordingly).

### 5. Database Initialization

```bash
# Start database first
docker-compose up -d postgres

# Wait for health check
docker-compose logs -f postgres

# Run migrations
docker-compose run --rm api alembic upgrade head
```

### 6. Start All Services

```bash
docker-compose up -d
```

### 7. Verify Deployment

```bash
# Check all services healthy
docker-compose ps

# Test API
curl https://teslalauncher-api.onrender.com/health

# Check logs
docker-compose logs -f api
```

## Environment Variables

| Variable | Description | Default |
| ---------- | ------------- | --------- |
| `DB_PASSWORD` | PostgreSQL password | Required |
| `MINIO_ROOT_USER` | MinIO admin user | teslalauncher |
| `MINIO_ROOT_PASSWORD` | MinIO admin password | Required |
| `MINIO_BUCKET` | Storage bucket name | teslalauncher-instances |
| `JWT_SECRET` | JWT signing key | Required (64+ chars) |
| `JWT_ALGORITHM` | JWT algorithm | HS256 |
| `ACCESS_TOKEN_EXPIRE_MINUTES` | Access token TTL | 30 |
| `REFRESH_TOKEN_EXPIRE_DAYS` | Refresh token TTL | 30 |
| `CORS_ORIGINS` | Allowed origins | ["http://localhost:3000"] |
| `LOG_LEVEL` | Log level | INFO |
| `RATE_LIMIT_REQUESTS` | Requests per window | 100 |
| `MAX_FILE_SIZE` | Max upload size (bytes) | 10GB |

## Monitoring

### Health Checks

```bash
# API health
curl https://teslalauncher-api.onrender.com/health

# Database
docker-compose exec postgres pg_isready -U teslalauncher

# MinIO
curl -f http://localhost:9000/minio/health/live
```

### Logs

```bash
# All services
docker-compose logs -f

# Specific service
docker-compose logs -f api
docker-compose logs -f postgres
docker-compose logs -f minio
```

### Metrics (Prometheus)

Add to `docker-compose.yml`:

```yaml
prometheus:
  image: prom/prometheus
  volumes:
    - ./prometheus.yml:/etc/prometheus/prometheus.yml
  ports:
    - "9090:9090"
```

## Backup & Recovery

### Automated Backups

```bash
# Add to crontab
0 2 * * * /opt/teslalauncher/scripts/backup.sh
```

Backup script (`scripts/backup.sh`):

```bash
#!/bin/bash
BACKUP_DIR="/backups/$(date +%Y%m%d)"
mkdir -p $BACKUP_DIR

# Database
docker-compose exec -T postgres pg_dump -U teslalauncher teslalauncher | gzip > $BACKUP_DIR/db.sql.gz

# MinIO (using mc mirror)
mc mirror minio/teslalauncher-instances $BACKUP_DIR/minio/

# Cleanup old backups (keep 30 days)
find /backups -type d -mtime +30 -exec rm -rf {} \;
```

### Recovery

```bash
# Stop services
docker-compose stop api

# Restore database
gunzip -c /backups/20261202/db.sql.gz | docker-compose exec -T postgres psql -U teslalauncher teslalauncher

# Restore MinIO
mc mirror /backups/20261202/minio/ minio/teslalauncher-instances/

# Restart
docker-compose start api
```

## Scaling

### Horizontal Scaling (API)

```yaml
# docker-compose.yml
services:
  api:
    deploy:
      replicas: 3
    # Add load balancer upstream
```

### Database Scaling

- Read replicas for query distribution
- Connection pooling (PgBouncer)
- Partitioning for large tables

### Storage Scaling

- MinIO distributed mode (4+ nodes)
- Erasure coding for durability
- Multiple buckets for isolation

## Maintenance

### Updates

```bash
# Pull latest images
docker-compose pull

# Rebuild API with latest code
docker-compose build api

# Rolling restart
docker-compose up -d --no-deps api
```

### Database Maintenance

```bash
# Vacuum analyze (weekly)
docker-compose exec postgres psql -U teslalauncher -c "VACUUM ANALYZE;"

# Reindex (monthly)
docker-compose exec postgres psql -U teslalauncher -c "REINDEX DATABASE teslalauncher;"
```

### MinIO Maintenance

```bash
# Heal corrupted objects
docker-compose exec minio mc admin heal minio/teslalauncher-instances

# Check disk usage
docker-compose exec minio mc admin info minio
```

## Troubleshooting

### Common Issues

| Issue | Solution |
| ------- | ---------- |
| API returns 502 | Check API logs, ensure DB/MinIO healthy |
| DB connection refused | Verify postgres container running, check password |
| MinIO upload fails | Check bucket exists, credentials correct |
| SSL certificate error | Verify cert paths, permissions, domain match |
| Rate limited | Check nginx rate limits, adjust if needed |

### Debug Mode

```bash
# Enable debug logging
echo "LOG_LEVEL=DEBUG" >> .env
docker-compose restart api
```

## Security Hardening

### Firewall

```bash
# Only allow necessary ports
ufw allow 22/tcp    # SSH
ufw allow 80/tcp    # HTTP (redirect)
ufw allow 443/tcp   # HTTPS
ufw enable
```

### Fail2Ban

```bash
# Install
apt install fail2ban

# Configure for nginx
cat > /etc/fail2ban/jail.local <<EOF
[nginx-http-auth]
enabled = true
[nginx-limit-req]
enabled = true
EOF

systemctl restart fail2ban
```

### Database Security

```sql
-- Revoke public schema access
REVOKE ALL ON SCHEMA public FROM PUBLIC;
GRANT ALL ON SCHEMA public TO teslalauncher;

-- Enable row-level security (future)
ALTER TABLE instances ENABLE ROW LEVEL SECURITY;
```

## Support

- **Documentation**: <https://teslalauncher.com/docs>
- **Issues**: <https://github.com/TeslaLauncher/TeslaLauncher/issues>
- **Discord**: <https://teslalauncher.com/discord>
- **Email**: <support@teslalauncher.com>

---

*Document Version: 1.0*
*Last Updated: 2026-12-02*
