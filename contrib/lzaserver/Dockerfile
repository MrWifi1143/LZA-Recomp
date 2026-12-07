# lzaserver in a container - in the server's own repository (MrWifi1143/LZA-Server; from the recomps' repository:
# sh contrib/lzaserver/split-repo.sh /tmp/lzaserver first, then build there):
#   docker build -t lzaserver .
#   docker run -dit --name lzaserver -p 39200:39200/udp -p 39200:39200/tcp -v lzaserver-data:/data lzaserver
# Settings: /data/lzaserver.ini (written at the first start - edit it in the volume and `docker restart lzaserver`), or
# flags after the image name (--mode world --name "My server" ...). Console commands: `docker attach lzaserver`, type
# e.g. `players` / `adduser NAME`, leave with Ctrl-P Ctrl-Q (not Ctrl-C: that stops it). Guide: docs/server-guide.md.
FROM alpine:3.20 AS build
RUN apk add --no-cache build-base
COPY . /src
RUN LDFLAGS="-static -s" OUT=/out sh /src/build.sh

FROM alpine:3.20
RUN adduser -D -H -u 10001 lzaserver && mkdir /data && chown lzaserver /data
COPY --from=build /out/lzaserver /usr/local/bin/lzaserver
USER lzaserver
WORKDIR /data
VOLUME /data
EXPOSE 39200/udp 39200/tcp
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/lzaserver", "--config", "/data/lzaserver.ini", "--data", "/data/lzaserver-data"]
