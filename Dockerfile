# Impulse dashboard: built React app and the API in one image.
# Firmware stays on the boards and is not part of this image.
#
#   docker build -t impulse .
#   docker run --rm -p 127.0.0.1:3001:3001 \
#     --env-file apps/web/dashboard/backend/.env \
#     -e DATABASE_URL=postgres://USER@host.docker.internal:5432/impulse \
#     -e APP_URL=http://localhost:3001 \
#     impulse

FROM node:26-bookworm-slim AS build
WORKDIR /app
COPY apps/web/dashboard/package.json apps/web/dashboard/package-lock.json ./
COPY apps/web/dashboard/frontend/package.json frontend/package.json
COPY apps/web/dashboard/backend/package.json backend/package.json
RUN npm ci
COPY apps/web/dashboard/frontend frontend
COPY apps/web/dashboard/backend backend
RUN npm run build

FROM node:26-bookworm-slim AS runtime
WORKDIR /app
ENV NODE_ENV=production
ENV PORT=3001
ENV STATIC_DIR=/app/frontend/dist
COPY apps/web/dashboard/package.json apps/web/dashboard/package-lock.json ./
COPY apps/web/dashboard/frontend/package.json frontend/package.json
COPY apps/web/dashboard/backend/package.json backend/package.json
RUN npm ci --omit=dev && npm cache clean --force
COPY --from=build /app/backend/dist backend/dist
COPY --from=build /app/frontend/dist frontend/dist
USER node
EXPOSE 3001
HEALTHCHECK --interval=30s --timeout=3s --start-period=20s --retries=3 \
  CMD node -e "fetch('http://127.0.0.1:3001/api/health').then((r)=>process.exit(r.ok?0:1)).catch(()=>process.exit(1))"
CMD ["node", "backend/dist/index.js"]
