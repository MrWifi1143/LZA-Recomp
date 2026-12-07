# lzaserver in a container (build context: the repository root):
#   docker build -f contrib/lzaserver/Dockerfile -t lzaserver .
#   docker run -dit --name lzaserver -p 39200:39200/udp -p 39200:39200/tcp -v lzaserver-data:/data lzaserver
# Settings: /data/lzaserver.ini (written at the first start - edit it in the volume and `docker restart lzaserver`), or
# flags after the image name (--mode world --name "My server" ...). Console commands: `docker attach lzaserver`, type
# e.g. `players` / `adduser NAME`, leave with Ctrl-P Ctrl-Q (not Ctrl-C: that stops it). Guide: docs/server-guide.md.
FROM alpine:3.20 AS build
RUN apk add --no-cache build-base
WORKDIR /src
COPY contrib/lzaserver contrib/lzaserver
COPY runtime/acct_proto.h runtime/
COPY third_party/mbedtls third_party/mbedtls
COPY third_party/monocypher third_party/monocypher
RUN cc -O2 -static -s -Ithird_party/mbedtls/include -Ithird_party/mbedtls -Ithird_party/mbedtls/library \
       '-DMBEDTLS_CONFIG_FILE="lza_mbedtls_config.h"' -Iruntime -Ithird_party \
       contrib/lzaserver/lzaserver.c contrib/lzaserver/lzaserver_accounts.c third_party/monocypher/monocypher.c \
       third_party/mbedtls/library/*.c -o /lzaserver -lpthread

FROM alpine:3.20
RUN adduser -D -H -u 10001 lzaserver && mkdir /data && chown lzaserver /data
COPY --from=build /lzaserver /usr/local/bin/lzaserver
USER lzaserver
WORKDIR /data
VOLUME /data
EXPOSE 39200/udp 39200/tcp
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/lzaserver", "--config", "/data/lzaserver.ini", "--data", "/data/lzaserver-data"]
