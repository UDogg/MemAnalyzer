# syntax=docker/dockerfile:1
# Targets:  web (default) — the dashboard behind nginx
#           kernel        — boots the bare-metal kernel in QEMU and checks it

FROM node:26-alpine AS dashboard
WORKDIR /src/dashboard/app
COPY dashboard/app/package.json dashboard/app/package-lock.json ./
RUN npm ci
COPY dashboard/app ./
RUN npm test && npm run build

FROM ubuntu:26.04 AS toolchain
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc libc6-dev make python3 qemu-system-x86 \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .

FROM toolchain AS build
COPY --from=dashboard /src/dashboard/app/dist/index.html dashboard/memanalyzer_v2.html
RUN make site

FROM toolchain AS kernel
RUN make build/kernel.elf && chown -R 10001 build
USER 10001
CMD ["make", "kernel-test"]

FROM nginxinc/nginx-unprivileged:stable-alpine AS web
COPY --from=build /src/build/site /usr/share/nginx/html
EXPOSE 8080
