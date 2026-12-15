FROM node:24-bookworm-slim AS build

RUN apt-get update \
    && apt-get install -y --no-install-recommends g++ \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY package.json package-lock.json ./
RUN npm ci

COPY . .
RUN npm run build && npm run build:bot

FROM node:24-bookworm-slim

ENV NODE_ENV=production \
    HOST=0.0.0.0 \
    PORT=10000 \
    VIRUS_WAR_DB=/app/.local/rooms.sqlite

WORKDIR /app
RUN install -d -o node -g node /app/.local

COPY --from=build /app/start.mjs ./
COPY --from=build /app/dist/ ./dist/
COPY --from=build /app/source/lib/ ./source/lib/
COPY --from=build /app/source/drizzle/ ./source/drizzle/
COPY --from=build /app/.local/bin/ ./.local/bin/

USER node
EXPOSE 10000
CMD ["node", "start.mjs"]
