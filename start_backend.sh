#!/bin/bash
# TeslaLauncher Backend Startup Script
# Usage: ./start_backend.sh [dev|prod]

set -e

MODE="${1:-dev}"
BACKEND_DIR="$(dirname "$0")/backend"
DOCKER_DIR="$(dirname "$0")/docker"

echo "🚀 Starting TeslaLauncher Backend ($MODE mode)"

cd "$BACKEND_DIR"

if [ "$MODE" = "dev" ]; then
    echo "📦 Starting development backend with SQLite + Local Storage"
    
    # Check if .env exists
    if [ ! -f .env ]; then
        echo "📝 Creating .env from example..."
        cp .env.example .env
    fi
    
    # Create storage directory
    mkdir -p storage
    
    # Check if dependencies are installed
    if ! python -c "import fastapi, sqlalchemy, pydantic, uvicorn" 2>/dev/null; then
        echo "❌ Dependencies not installed. Please install them:"
        echo "   pip install -r requirements.txt"
        echo "   pip install aiofiles"
        exit 1
    fi
    
    # Run with hot reload
    echo "🚀 Starting API server on http://localhost:8000"
    echo "📚 API docs at http://localhost:8000/docs"
    uvicorn main:app --host 0.0.0.0 --port 8000 --reload
    
elif [ "$MODE" = "prod" ]; then
    echo "🐳 Starting production stack with Docker Compose"
    cd "$DOCKER_DIR"
    
    if [ ! -f .env ]; then
        echo "📝 Creating .env from example..."
        cp .env.example .env
        echo "⚠️  Please edit .env with your configuration!"
    fi
    
    echo "🐳 Starting containers..."
    docker-compose up -d
    
    echo "✅ Services started:"
    echo "   API: http://localhost:8000"
    echo "   API Docs: http://localhost:8000/docs"
    echo "   MinIO Console: http://localhost:9001"
    echo "   PostgreSQL: localhost:5432"
    
else
    echo "Usage: $0 [dev|prod]"
    echo "  dev  - Development mode (SQLite + local storage)"
    echo "  prod - Production mode (Docker with PostgreSQL + MinIO)"
    exit 1
fi