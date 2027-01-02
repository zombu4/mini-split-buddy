# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The clean server check (design 10.2): every accepted state, and one failing server for each line."""
import unittest

from msbsetup import checks, common
from tests import fakerun


class CheckTest(unittest.TestCase):
    def setUp(self):
        self.machine = fakerun.FakeMachine()
        self.addCleanup(self.machine.close)

    def failed(self):
        before = self.machine.tree()
        found = checks.clean_server(self.machine, self.machine.root)
        self.assertEqual(self.machine.effects(), [])      # no command with an effect ran
        self.assertEqual(self.machine.tree(), before)
        return found

    def assert_line(self, number):
        found = self.failed()
        self.assertTrue(found and all(line.startswith("line %d:" % number) for line in found), found)

    def test_plain_server(self):
        self.assertEqual(self.failed(), [])

    def test_stock_nginx(self):
        self.machine.stock_nginx()
        self.assertEqual(self.failed(), [])

    def test_quiet_nginx_like_a_real_one(self):
        self.machine.quiet_nginx()
        self.assertEqual(self.failed(), [])
        survey = checks.survey(self.machine, self.machine.root)
        self.assertEqual(survey.quiet_reply, "example reply")
        self.assertEqual(survey.site.server_name, "web.example.org")
        self.assertEqual(survey.site.key, "/etc/ssl/example/site.key")

    def test_every_failed_line_says_what_to_do(self):
        self.machine.packages.add("mosquitto")
        self.machine.listening.append("tcp LISTEN 0 511 0.0.0.0:8883 0.0.0.0:*")
        found = self.failed()
        self.assertEqual(len(found), 2)
        for line in found:
            self.assertIn("What to do: ", line)
        self.assertEqual(sorted(checks.REMEDIES), list(range(1, 10)))

    def test_line_1_other_system(self):
        self.machine.put("/etc/os-release", 'ID=ubuntu\nVERSION_ID="24.04"\n')
        self.assert_line(1)

    def test_line_2_listener(self):
        self.machine.listening.append("tcp LISTEN 0 511 0.0.0.0:8080 0.0.0.0:*")
        self.assert_line(2)

    def test_dongle_port_taken_on_loopback_names_the_ports_option(self):
        for address, port in (("127.0.0.1", 8883), ("[::1]", 8884)):
            with self.subTest(port=port):
                kept = list(self.machine.listening)
                self.machine.listening.append("tcp LISTEN 0 511 %s:%d %s:*" % (address, port, address))
                found = self.failed()
                self.assertEqual(len(found), 1, found)
                self.assertIn("TCP port %d" % port, found[0])
                self.assertIn("run again with --ports <broker>,<sign-up>", found[0])
                # With the dongles moved elsewhere that listener is in nobody's way.
                self.assertEqual(checks.survey(self.machine, self.machine.root, (9883, 9884)).failed, [])
                self.machine.listening = kept

    def test_moved_dongle_port_taken_on_loopback(self):
        self.machine.listening.append("tcp LISTEN 0 511 127.0.0.1:9884 0.0.0.0:*")
        self.assertEqual(self.failed(), [])
        found = checks.survey(self.machine, self.machine.root, (9883, 9884)).failed
        self.assertTrue(len(found) == 1 and "--ports" in found[0], found)

    def test_dongle_port_taken_to_the_outside(self):
        self.machine.listening.append("tcp LISTEN 0 511 0.0.0.0:8883 0.0.0.0:*")
        found = self.failed()
        self.assertEqual(len(found), 1, found)
        self.assertIn("Stop and remove that program", found[0])
        self.assertIn("--ports <broker>,<sign-up>) do not help", found[0])

    def test_line_2_udp(self):
        self.machine.listening.append("udp UNCONN 0 0 0.0.0.0:5353 0.0.0.0:*")
        self.assert_line(2)

    def test_line_2_web_port_without_nginx(self):
        self.machine.listening.append("tcp LISTEN 0 511 *:80 *:*")
        self.assert_line(2)

    def test_line_3_broker(self):
        self.machine.packages.add("mosquitto")
        self.assert_line(3)

    def test_line_3_containers(self):
        self.machine.packages.add("docker.io")
        self.assert_line(3)

    def test_line_4_another_site(self):
        self.machine.stock_nginx()
        self.machine.put("/etc/nginx/sites-enabled/blog", "server { listen 80; server_name blog.example.org; }\n")
        self.assertTrue(any(line.startswith("line 4:") for line in self.failed()))

    def test_line_4_second_directive_kind_in_the_holding_site(self):
        self.machine.quiet_nginx()
        text = fakerun.fixture("nginx-holding-site").replace("    location / {", "    add_header X-A b;\n    location / {")
        self.machine.put("/etc/nginx/sites-available/holding", text)
        self.assertTrue(any("holding is not part" in line for line in self.failed()))

    def test_line_4_second_server_name_in_the_holding_site(self):
        self.machine.quiet_nginx()
        text = fakerun.fixture("nginx-holding-site").replace("server_name web.example.org;",
                                                             "server_name web.example.org other.example.org;")
        self.machine.put("/etc/nginx/sites-available/holding", text)
        self.assertTrue(any("holding is not part" in line for line in self.failed()))

    def test_line_4_module_that_is_no_link(self):
        self.machine.stock_nginx()
        self.machine.put("/etc/nginx/modules-enabled/own.conf", "load_module /tmp/x.so;\n")
        self.assertTrue(any(line.startswith("line 4:") for line in self.failed()))

    def test_line_4_server_block_in_nginx_conf(self):
        self.machine.stock_nginx()
        self.machine.put("/etc/nginx/nginx.conf", "events {}\nstream { server { listen 25; } }\n")
        self.assertTrue(any(line.startswith("line 4:") for line in self.failed()))

    def test_line_4_too_wide_real_ip(self):
        self.machine.quiet_nginx()
        self.machine.put("/etc/nginx/conf.d/10-realip.conf", "set_real_ip_from 0.0.0.0/0;\nreal_ip_header X-A;\n")
        self.assertTrue(any(line.startswith("line 4:") for line in self.failed()))

    def test_line_5_database(self):
        self.machine.packages.add("mariadb-server")
        self.machine.databases.append("shop")
        self.assert_line(5)

    def test_line_5_user(self):
        self.machine.packages.add("mariadb-server")
        self.machine.db_users.append("alice")
        self.assert_line(5)

    def test_line_5_waits_for_a_login(self):
        self.machine.packages.add("mariadb-server")
        self.machine.refuse_root_login = True
        survey = checks.survey(self.machine, self.machine.root)
        self.assertTrue(survey.db_needs_login)
        self.assertEqual(survey.failed, [])

    def test_line_6_certbot(self):
        self.machine.put("/etc/letsencrypt/renewal/old.example.org.conf", "")
        self.assert_line(6)

    def test_line_7_web_folder(self):
        self.machine.put("/var/www/shop/index.html", "")
        self.assert_line(7)

    def test_line_8_other_rule(self):
        self.machine.rules = ["ufw allow 25/tcp"]
        self.machine.active = True
        self.assert_line(8)

    def test_line_8_other_chain(self):
        self.machine.active = True
        self.machine.fail[("iptables-save",)] = common.Result(0, "*filter\n:INPUT DROP [0:0]\n:DOCKER - [0:0]\n")
        self.machine.nft = "table ip filter\ntable ip6 filter\n"
        self.assert_line(8)

    def test_line_8_other_table(self):
        self.machine.active = True
        self.machine.nft += "table inet mine\n"
        self.assert_line(8)

    def test_line_9_installed(self):
        self.machine.put("/etc/msb-cloud/leftover", "")
        self.assert_line(9)


class ParserTest(unittest.TestCase):
    def test_quotes_and_comments(self):
        tree = checks.parse_nginx('# a\nmore_set_headers "Server: a # b";\nserver { listen 80; # c\n }\n')
        self.assertEqual(tree[0], (("more_set_headers", "Server: a # b"), None))
        self.assertEqual(tree[1], (("server",), [(("listen", "80"), None)]))

    def test_broken_text(self):
        for text in ("server {", "}", "listen 80"):
            with self.assertRaises(ValueError):
                checks.parse_nginx(text)


if __name__ == "__main__":
    unittest.main()
