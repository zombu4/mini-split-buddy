# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# The text of every configuration file the installer writes, except the broker's (mosquitto.py): the whole nginx.conf
# (design 4.1, 4.2, 4.4, 9.5), the proxy's range file, the web app's service and the timers.
#
# nginx.conf here includes neither conf.d nor sites-enabled: files that were there take no effect (design 9.1, 10.2)
# and are archived and removed (leftovers.py).
from . import common

# Every error status nginx can produce (design 4.2); each answers the reply text instead of a built-in page.
ERROR_CODES = (400, 401, 403, 404, 405, 408, 411, 412, 413, 414, 415, 416, 421, 429, 431, 494, 495, 496, 497,
               500, 501, 502, 503, 504, 505, 507)

HEAD = "# Written by the Mini Split Buddy gateway installer. A change made here by hand is asked about before an\n" \
       "# upgrade replaces it.\n"


def proxy_geo(ranges):
    """The lines `geo $msb_from_proxy` includes; empty without a proxy."""
    return "".join("%s 1;\n" % r for r in ranges)


def error_body(a):
    """The body of every error reply nginx makes itself."""
    return a.reply_text


def _main(a, stream, http):
    return HEAD + """user www-data;
worker_processes auto;
pid /run/nginx.pid;
error_log /var/log/nginx/error.log;
include /etc/nginx/modules-enabled/*.conf;

# Each proxied connection takes two; a reload, as at a certificate renewal, ends long connections within the hour.
worker_rlimit_nofile 32768;
worker_shutdown_timeout 1h;

events {
    worker_connections 16384;
}

""" + stream + http


def _http_head(a):
    """What holds for every web server here: no software name, no built-in page, no access log (design 4.2, 12)."""
    codes = " ".join(map(str, ERROR_CODES))
    return """http {
    include /etc/nginx/mime.types;
    default_type application/octet-stream;
    server_tokens off;
    etag off;
    more_set_headers "Server: %s";
    access_log off;
    autoindex off;
    server_names_hash_bucket_size 256;
    map_hash_bucket_size 256;
    error_page %s /e;

""" % (a.reply_text, codes)


def _error_location():
    return """        location = /e {
            internal;
            root %s;
            default_type text/plain;
            client_max_body_size 0;
        }
""" % common.STATE_DIR


def _port80(a):
    """Port 80 answers nothing; with Let's Encrypt the web name's server answers its check too (design 4.3)."""
    text = """    server {
        listen 80 default_server;
        listen [::]:80 default_server;
        return 444;
    }
"""
    if a.cert_way == 2:
        text += """    server {
        listen 80;
        listen [::]:80;
        server_name %s;
        location /.well-known/acme-challenge/ {
            root %s;
            default_type text/plain;
            try_files $uri =404;
        }
%s        location / {
            return 444;
        }
    }
""" % (a.web_name, common.ACME_ROOT, _error_location())
    return text


def nginx_http80(a):
    """The whole nginx.conf with only the port 80 servers: what certbot runs against the first time."""
    return _main(a, "", _http_head(a) + _port80(a) + "}\n")


def _stream(a):
    """The front door: by the name the client sends, to the broker, the sign-up server or the website; anything else,
    and bytes that are not TLS, is closed with nothing sent (design 4.1)."""
    text = """stream {
    error_log /var/log/nginx/error.log crit;
    preread_timeout 10s;
    map_hash_bucket_size 256;
"""
    for name, host, port in (("msb_web", a.web_name, common.LOOPBACK_WEB_PORT),
                             ("msb_broker", a.dongle_name, common.LOOPBACK_BROKER_PORT),
                             ("msb_enrol", a.dongle_name, common.LOOPBACK_ENROL_PORT)):
        # /run/msb-closed is never made, so the connect fails and nginx closes the client.
        text += """
    map $ssl_preread_server_name $%s {
        %s 127.0.0.1:%d;
        default unix:/run/msb-closed;
    }
""" % (name, host, port)
    for name, port, proxy_protocol in (("msb_web", 443, True), ("msb_broker", a.broker_port, False),
                                       ("msb_enrol", a.enrol_port, True)):
        text += """
    server {
        listen %d;
        listen [::]:%d;
        ssl_preread on;
%s        proxy_pass $%s;
    }
""" % (port, port, "        proxy_protocol on;\n" if proxy_protocol else "", name)
    return text + "}\n\n"


def _inner_default(port, protocols):
    """A request for any other name gets no reply. The TLS versions stand here too: nginx takes them from the
    default server of a port."""
    return """    server {
        listen 127.0.0.1:%d ssl proxy_protocol default_server;
        set_real_ip_from 127.0.0.1;
        real_ip_header proxy_protocol;
        ssl_protocols %s;
        ssl_reject_handshake on;
        return 444;
    }
""" % (port, protocols)


def cert_files(a):
    """(certificate, key) of the website (design 4.3)."""
    if a.cert_way == 2:
        live = "/etc/letsencrypt/live/%s" % a.web_name
        return live + "/fullchain.pem", live + "/privkey.pem"
    return common.WEB_CRT, common.WEB_KEY


def nginx_conf(a):
    """The whole nginx.conf."""
    cert, key = cert_files(a)
    client_cert = ""
    if a.proxy_ca:
        # Authenticated origin pulls: only the proxy's client certificate is let in (design 4.4).
        client_cert = """        ssl_client_certificate %s;
        ssl_verify_client on;
""" % common.PROXY_CA
    http = _http_head(a) + """    # The visitor's address: CF-Connecting-IP is believed only on a connection from a published range.
    geo $msb_from_proxy {
        default 0;
        include %s;
    }
    map $http_cf_connecting_ip $msb_cf {
        "" $remote_addr;
        default $http_cf_connecting_ip;
    }
    map $msb_from_proxy $msb_addr {
        1 $msb_cf;
        default $remote_addr;
    }
    map $http_upgrade $msb_connection {
        default upgrade;
        "" close;
    }

    limit_req_zone $msb_addr zone=msbweb:10m rate=10r/s;
    limit_req_zone $binary_remote_addr zone=msbenrol:10m rate=60r/m;
    limit_conn_zone $binary_remote_addr zone=msbenrolconn:10m;
    limit_req_status 429;
    limit_conn_status 429;
    # A refused request is not an error to log: it would keep visitors' addresses.
    limit_req_log_level info;
    limit_conn_log_level info;

    upstream msb_web_app {
        server unix:/run/msb-web/web.sock;
    }

""" % common.PROXY_GEO
    http += _port80(a)
    # The website.
    http += _inner_default(common.LOOPBACK_WEB_PORT, "TLSv1.2 TLSv1.3")
    http += """    server {
        listen 127.0.0.1:%d ssl proxy_protocol;
        server_name %s;
        set_real_ip_from 127.0.0.1;
        real_ip_header proxy_protocol;
        ssl_certificate %s;
        ssl_certificate_key %s;
        ssl_protocols TLSv1.2 TLSv1.3;
        add_header Strict-Transport-Security "max-age=31536000" always;
%s        limit_req zone=msbweb burst=20 nodelay;
        client_max_body_size 16k;
%s        # The sign-up of dongles is not reachable by the web name.
        location /dongle/ {
            return 404;
        }
        location / {
            proxy_pass http://msb_web_app;
            proxy_http_version 1.1;
            proxy_set_header Host $host;
            proxy_set_header X-MSB-Client $msb_addr;
            proxy_set_header Upgrade $http_upgrade;
            proxy_set_header Connection $msb_connection;
            proxy_read_timeout 90s;
        }
    }
""" % (common.LOOPBACK_WEB_PORT, a.web_name, cert, key, client_cert, _error_location())
    # The dongles' sign-up (design 5.3, 9.5): the dongle key, one path, POST only.
    http += _inner_default(common.LOOPBACK_ENROL_PORT, "TLSv1.2")
    http += """    server {
        listen 127.0.0.1:%d ssl proxy_protocol;
        server_name %s;
        set_real_ip_from 127.0.0.1;
        real_ip_header proxy_protocol;
        ssl_certificate %s;
        ssl_certificate_key %s;
        ssl_protocols TLSv1.2;
        limit_req zone=msbenrol burst=20 nodelay;
        limit_conn msbenrolconn 8;
        client_max_body_size 512;
        client_header_timeout 10s;
        client_body_timeout 10s;
        keepalive_timeout 0;
%s        location = /dongle/v1/enrol {
            if ($request_method != POST) {
                return 444;
            }
            # The dongle reads at most 512 bytes, headers and all: what only a browser needs is left out.
            proxy_hide_header Content-Security-Policy;
            proxy_hide_header X-Content-Type-Options;
            proxy_hide_header Referrer-Policy;
            proxy_pass http://msb_web_app;
            proxy_set_header Host $host;
            proxy_set_header X-MSB-Client $remote_addr;
        }
        location / {
            return 444;
        }
    }
}
""" % (common.LOOPBACK_ENROL_PORT, a.dongle_name, common.DONGLE_CRT, common.DONGLE_KEY, _error_location())
    return _main(a, _stream(a), http)


def web_unit():
    """msb-web.service. The app makes its socket msbweb:www-data 0660, so nginx can use it and nobody else (design
    9.1)."""
    return """[Unit]
Description=Mini Split Buddy gateway web app
After=network-online.target mariadb.service mosquitto.service
Wants=network-online.target

[Service]
User=msbweb
Group=msbweb
# The app gives its socket to nginx's group, so it has to belong to it.
SupplementaryGroups=www-data
RuntimeDirectory=msb-web
RuntimeDirectoryMode=0755
Environment=PYTHONPATH=%s/app
ExecStart=/usr/bin/python3 -B -s -m msbweb.app --env %s --socket /run/msb-web/web.sock
Restart=on-failure
RestartSec=2
MemoryMax=256M
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes

[Install]
WantedBy=multi-user.target
""" % (common.CURRENT, common.WEB_ENV)


def _timer(what, program, when):
    service = """[Unit]
Description=Mini Split Buddy gateway: %s

[Service]
Type=oneshot
ExecStart=%s/%s
""" % (what, common.SBIN, program)
    timer = """[Unit]
Description=Mini Split Buddy gateway: %s

[Timer]
OnCalendar=%s
RandomizedDelaySec=30min
Persistent=true

[Install]
WantedBy=timers.target
""" % (what, when)
    return {program + ".service": service, program + ".timer": timer}


def timer_units(a):
    """{file name: text} of the timers this install has: the nightly backup, the daily certificate check for a pasted
    certificate, the daily look at the proxy's ranges."""
    units = _timer("nightly backup", "msb-backup", "*-*-* 02:30:00")
    if a.cert_way == 1:
        units.update(_timer("certificate expiry check", "msb-certcheck", "*-*-* 04:00:00"))
    if a.proxied:
        units.update(_timer("proxy range check", "msb-ranges", "*-*-* 04:30:00"))
    return units


def renewal_hook():
    """certbot runs this after a renewal (way 2)."""
    return "#!/bin/sh\n# Mini Split Buddy gateway: nginx reads the renewed certificate.\nsystemctl reload nginx\n"
