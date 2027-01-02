# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""nginx, firewall and unit texts (design 4, 9.5, 10.4)."""
import json
import unittest

from msbsetup import checks, common, firewall, render
from tests import fakerun


def answers(**changes):
    return fakerun.answers(**changes)


def servers(tree, block):
    """The server blocks of the `block` ("stream" or "http") of a parsed nginx.conf, as lists of word tuples."""
    body = [children for words, children in tree if words == (block,)][0]
    return [children for words, children in body if words == ("server",)]


def plain(server):
    return [words for words, children in server if children is None]


class NginxTest(unittest.TestCase):
    def setUp(self):
        self.text = render.nginx_conf(answers())
        self.tree = checks.parse_nginx(self.text)
        self.stream = [c for w, c in self.tree if w == ("stream",)][0]
        self.http = [c for w, c in self.tree if w == ("http",)][0]

    def test_stream_maps_and_three_servers(self):
        maps = {words[2]: [w for w, _ in children] for words, children in self.stream if words[0] == "map"}
        closed = ("default", "unix:/run/msb-closed")
        self.assertEqual(maps["$msb_web"], [("web.example.org", "127.0.0.1:18443"), closed])
        self.assertEqual(maps["$msb_broker"], [("dongle.example.org", "127.0.0.1:18883"), closed])
        self.assertEqual(maps["$msb_enrol"], [("dongle.example.org", "127.0.0.1:18884"), closed])
        found = servers(self.tree, "stream")
        self.assertEqual(len(found), 3)
        for server, port, proxied, name in zip(found, (443, 8883, 8884), (True, False, True),
                                               ("$msb_web", "$msb_broker", "$msb_enrol")):
            lines = plain(server)
            self.assertIn(("listen", str(port)), lines)
            self.assertIn(("listen", "[::]:%d" % port), lines)
            self.assertIn(("ssl_preread", "on"), lines)
            self.assertIn(("proxy_pass", name), lines)
            self.assertEqual(("proxy_protocol", "on") in lines, proxied)
        stream_lines = [w for w, c in self.stream if c is None]
        self.assertIn(("preread_timeout", "10s"), stream_lines)
        self.assertIn(("error_log", "/var/log/nginx/error.log", "crit"), stream_lines)

    def test_main_values(self):
        lines = [w for w, c in self.tree if c is None]
        self.assertIn(("worker_rlimit_nofile", "32768"), lines)
        self.assertIn(("worker_shutdown_timeout", "1h"), lines)
        self.assertIn(("include", "/etc/nginx/modules-enabled/*.conf"), lines)
        self.assertIn("worker_connections 16384;", self.text)
        self.assertNotIn("conf.d", self.text.replace("modules-enabled/*.conf", ""))
        self.assertNotIn("sites-enabled", self.text)

    def test_nothing_names_the_software(self):
        lines = [w for w, c in self.http if c is None]
        self.assertIn(("server_tokens", "off"), lines)
        self.assertIn(("etag", "off"), lines)
        self.assertIn(("more_set_headers", "Server: example reply"), lines)
        self.assertIn(("access_log", "off"), lines)
        page = [w for w in lines if w[0] == "error_page"][0]
        codes = "400 401 403 404 405 408 411 412 413 414 415 416 421 429 431 494 495 496 497 500 501 502 503 504 505 507"
        self.assertEqual(" ".join(page[1:-1]), codes)

    def test_visitor_address_and_limits(self):
        self.assertIn("include /etc/msb-cloud/proxy-ranges.geo;", self.text)
        self.assertIn("map $msb_from_proxy $msb_addr", self.text)
        self.assertIn("limit_req_zone $msb_addr zone=msbweb:10m rate=10r/s;", self.text)
        self.assertIn("limit_req zone=msbweb burst=20 nodelay;", self.text)
        self.assertIn("limit_req_zone $binary_remote_addr zone=msbenrol:10m rate=60r/m;", self.text)
        for line in ("limit_req zone=msbenrol burst=20 nodelay;", "limit_conn msbenrolconn 8;",
                     "client_max_body_size 512;", "client_header_timeout 10s;", "client_body_timeout 10s;",
                     "keepalive_timeout 0;", "limit_req_status 429;", "limit_conn_status 429;"):
            self.assertIn(line, self.text)

    def test_inner_servers(self):
        found = servers(self.tree, "http")
        defaults = [s for s in found if ("ssl_reject_handshake", "on") in plain(s)]
        self.assertEqual(len(defaults), 2)
        for server in defaults:
            self.assertIn(("return", "444"), plain(server))
        web = [s for s in found if ("server_name", "web.example.org") in plain(s)][0]
        locations = {w: [x for x, _ in c] for w, c in web if c is not None}
        self.assertEqual(locations[("location", "/dongle/")], [("return", "404")])
        self.assertIn(("proxy_set_header", "X-MSB-Client", "$msb_addr"), locations[("location", "/")])

    def test_hsts_on_the_website_alone(self):
        header = 'add_header Strict-Transport-Security "max-age=31536000" always;'
        self.assertEqual(self.text.count("Strict-Transport-Security"), 1)
        self.assertNotIn("includeSubDomains", self.text)
        self.assertNotIn("preload", self.text)
        block = [b for b in self.text.split("    server {") if "server_name web.example.org;" in b][0]
        self.assertIn(header, block)

    def test_client_certificate_only_with_a_ca_file(self):
        self.assertNotIn("ssl_verify_client", self.text)
        with_ca = render.nginx_conf(answers(proxy_ca="-----BEGIN CERTIFICATE-----\n"))
        self.assertIn("ssl_client_certificate /etc/msb-cloud/proxy-ca.pem;", with_ca)
        self.assertIn("ssl_verify_client on;", with_ca)

    def test_lets_encrypt_port_80(self):
        only80 = render.nginx_http80(answers(proxied=False, cert_way=2))
        tree = checks.parse_nginx(only80)
        self.assertEqual(len(servers(tree, "http")), 2)
        self.assertIn("/.well-known/acme-challenge/", only80)
        self.assertNotIn("stream {", only80)
        self.assertNotIn("ssl_certificate", only80)
        full = render.nginx_conf(answers(proxied=False, cert_way=2))
        self.assertIn("/etc/letsencrypt/live/web.example.org/fullchain.pem", full)

    def test_proxy_geo(self):
        self.assertEqual(render.proxy_geo(["198.51.100.0/24", "2001:db8::/32"]),
                         "198.51.100.0/24 1;\n2001:db8::/32 1;\n")
        self.assertEqual(render.proxy_geo([]), "")

    def test_web_unit(self):
        unit = render.web_unit()
        for line in ("MemoryMax=256M", "Restart=on-failure", "User=msbweb"):
            self.assertIn(line + "\n", unit)

    def test_timers(self):
        self.assertIn("msb-certcheck.timer", render.timer_units(answers()))
        self.assertIn("msb-ranges.timer", render.timer_units(answers()))
        other = render.timer_units(answers(proxied=False, cert_way=2))
        self.assertEqual(sorted(other), ["msb-backup.service", "msb-backup.timer"])

    def test_longest_enrolment_answer_fits_the_dongles_read(self):
        """User name 32, reply text 64: headers and body at most 512 bytes."""
        body = json.dumps({"state": "done", "account": "u" * 32}, separators=(",", ":"))
        headers = ["HTTP/1.1 200 OK", "Server: " + "r" * 64, "Date: Thu, 30 Dec 2026 12:00:00 GMT",
                   "Content-Type: application/json", "Content-Length: %d" % len(body), "Connection: close",
                   "Cache-Control: no-store"]
        self.assertLessEqual(len("\r\n".join(headers) + "\r\n\r\n" + body), 512)
        for name in ("Content-Security-Policy", "X-Content-Type-Options", "Referrer-Policy"):
            self.assertIn("proxy_hide_header %s;" % name, self.text)


class FirewallTest(unittest.TestCase):
    def rules(self, lines=None):
        lines = lines if lines is not None else fakerun.fixture("ufw-added-proxied.txt").splitlines()
        return [firewall.parse_rule(line) for line in lines if line.startswith("ufw ")]

    def test_parse(self):
        rule = firewall.parse_rule("ufw allow from 192.0.2.0/24 to any port 22 proto tcp comment 'ssh range'")
        self.assertEqual((rule.ports, rule.source, rule.proto, rule.comment), ((22,), "192.0.2.0/24", "tcp",
                                                                               "ssh range"))
        self.assertEqual(firewall.parse_rule("ufw allow 80,443/tcp").ports, (80, 443))
        self.assertEqual(firewall.parse_rule("ufw allow 'Nginx Full'").ports, (80, 443))
        self.assertEqual(firewall.parse_rule("ufw allow OpenSSH").ports, (22,))
        for line in ("ufw deny 25", "ufw limit ssh", "ufw allow in on eth0 to any port 22",
                     "ufw allow from 192.0.2.1 port 53"):
            self.assertFalse(firewall.parse_rule(line).simple, line)

    def test_ranges(self):
        self.assertEqual(firewall.parse_ranges(fakerun.RANGES4, fakerun.RANGES6), fakerun.RANGES)
        for four, six in (("", fakerun.RANGES6), (fakerun.RANGES4, ""), ("0.0.0.0/0\n", fakerun.RANGES6),
                          ("10.0.0.0/7\n", fakerun.RANGES6), (fakerun.RANGES4, "2001::/15\n"),
                          (fakerun.RANGES4, "198.51.100.0/24\n"), ("nonsense\n", fakerun.RANGES6)):
            with self.assertRaises(ValueError):
                firewall.parse_ranges(four, six)

    def test_limit_block_behind_a_proxy(self):
        block = firewall.limit_block(4, answers())
        self.assertTrue(block.startswith(firewall.BEGIN + "\n") and block.endswith(firewall.END + "\n"))
        for part in ("--connlimit-above 32 --connlimit-mask 32", "--connlimit-above 16 --connlimit-mask 32",
                     "--hashlimit-above 120/min --hashlimit-burst 300", "--hashlimit-above 30/min --hashlimit-burst 40",
                     "--hashlimit-above 256kb/s --hashlimit-burst 1mb", "--hashlimit-above 32kb/s --hashlimit-burst 64kb"):
            self.assertIn(part, block)
        self.assertNotIn("--dport 443", block)
        self.assertNotIn("--dport 80 ", block)
        self.assertNotIn("REJECT", block)
        names = [line.split("--hashlimit-name ")[1].split()[0] for line in block.splitlines() if "hashlimit-name" in line]
        self.assertEqual(len(names), len(set(names)))
        six = firewall.limit_block(6, answers())
        self.assertIn("-A ufw6-before-input", six)
        self.assertIn("--connlimit-mask 64", six)

    def test_limit_block_without_a_proxy(self):
        block = firewall.limit_block(4, answers(proxied=False))
        for port in (443, 80):
            self.assertIn("--dport %d --syn -m connlimit --connlimit-above 64" % port, block)
        self.assertIn("--hashlimit-above 120/min --hashlimit-burst 200", block)

    def test_insert_twice_is_once(self):
        text = fakerun.fixture("before.rules")
        block = firewall.limit_block(4, answers())
        once = firewall.insert_block(text, block)
        self.assertEqual(firewall.insert_block(once, block), once)
        self.assertEqual(once.count(firewall.BEGIN), 1)
        self.assertLess(once.index(firewall.END), once.index("RELATED,ESTABLISHED"))
        self.assertGreater(once.index(firewall.BEGIN), once.index(":ufw-before-forward"))
        self.assertEqual(firewall.remove_block(once), text)

    def test_ping(self):
        text = fakerun.fixture("before.rules")
        dropped = firewall.drop_ping(text)
        self.assertIn("-A ufw-before-input -p icmp --icmp-type echo-request -j DROP", dropped)
        self.assertIn("-A ufw-before-forward -p icmp --icmp-type echo-request -j ACCEPT", dropped)
        self.assertIn("destination-unreachable -j ACCEPT", dropped)
        self.assertEqual(firewall.drop_ping(dropped), dropped)
        self.assertEqual(firewall.restore_ping(dropped), text)

    def test_owner_shaped_server_gets_only_the_two_dongle_ports(self):
        plan = firewall.plan_rules(self.rules(), answers())
        self.assertEqual([" ".join(c.argv) for c in plan], ["ufw allow 8883/tcp", "ufw allow 8884/tcp"])

    def test_no_allow_beside_an_existing_one(self):
        existing = self.rules(["ufw allow 22/tcp", "ufw allow from 198.51.100.0/24 to any port 8883 proto tcp",
                               "ufw allow 443/tcp", "ufw allow 80/tcp"])
        plan = firewall.plan_rules(existing, answers(proxied=False))
        self.assertEqual([" ".join(c.argv) for c in plan], ["ufw allow 8884/tcp"])

    def test_fresh_server_behind_a_proxy(self):
        plan = [" ".join(c.argv) for c in firewall.plan_rules([], answers())]
        self.assertEqual(plan[0], "ufw allow 22/tcp")
        for source in fakerun.RANGES:
            self.assertIn("ufw allow from %s to any port 80,443 proto tcp" % source, plan)
        self.assertNotIn("ufw allow 443/tcp", plan)

    def test_compare_web(self):
        outside, missing = firewall.compare_web(self.rules(), fakerun.RANGES + ["192.0.2.128/25"])
        self.assertEqual((outside, missing), ([], ["192.0.2.128/25"]))
        outside, _ = firewall.compare_web(self.rules(["ufw allow 443/tcp"]), fakerun.RANGES)
        self.assertEqual(outside, ["anywhere"])
        self.assertEqual(firewall.compare_web([], fakerun.RANGES), ([], []))

    def test_delete_command_drops_the_comment(self):
        command = firewall.Command(("ufw", "allow", "8883/tcp", "comment", "x"))
        self.assertEqual(command.delete(), ["ufw", "delete", "allow", "8883/tcp"])


class ConstantsTest(unittest.TestCase):
    def test_loopback_ports(self):
        self.assertEqual((common.LOOPBACK_WEB_PORT, common.LOOPBACK_BROKER_PORT, common.LOOPBACK_ENROL_PORT,
                          common.LOOPBACK_APP_BROKER_PORT), (18443, 18883, 18884, 1883))


if __name__ == "__main__":
    unittest.main()
