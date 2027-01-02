# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
"""The installer's questions, summary and command line options, a case for each branch."""
import ipaddress
import json
import os
import smtplib
import tempfile
import unittest

from msbsetup import checks, common, firewall, questions
from tests import fakerun

PASSWORD = "correct horse battery"
# The questions that are gone: none of these words may stand in a prompt any more.
GONE = ("proxy", "port", "Authenticated", "calls itself", "Spare key", "mail for password", "Limit SSH", "Add it",
        "Apply these changes")
SIGN_IN = {"User name": "boss", "E-mail address:": "boss@example.org", "Password": PASSWORD,
           "The same again": PASSWORD}


class Base(unittest.TestCase):
    def setUp(self):
        self.machine = fakerun.FakeMachine()
        self.addCleanup(self.machine.close)
        self.machine.names = {"web.example.org": ["198.51.100.20"],
                              "dongle.example.org": [fakerun.SERVER_ADDRESS],
                              "plain.example.org": [fakerun.SERVER_ADDRESS]}


class NameTest(Base):
    def web(self, answers, site=None, io=None):
        io = io or fakerun.FakeIO(answers)
        name, proxied, _, ranges = questions.ask_web(io, self.machine, site)
        return (name, proxied), io, ranges

    def test_web_name_long_or_address_is_asked_again_and_cleaned(self):
        found, io, ranges = self.web({"Website name": ["", "192.0.2.10", "a" * 99 + ".org", " `\"Web.Example.Org.\"` "]})
        self.assertEqual((found, ranges), (("web.example.org", True), fakerun.RANGES))

    def test_all_addresses_at_cloudflare_is_proxied_and_told(self):
        found, io, _ = self.web({"Website name": "web.example.org"})
        self.assertEqual((found, len(io.asked)), (("web.example.org", True), 1))
        self.assertIn("web.example.org goes through Cloudflare's proxy.", io.text())

    def test_no_address_at_cloudflare_is_not_proxied(self):
        found, io, _ = self.web({"Website name": "plain.example.org"})
        self.assertEqual((found, len(io.asked)), (("plain.example.org", False), 1))
        self.assertIn("does not go through Cloudflare", io.text())

    def test_mixed_addresses_are_shown_and_looked_up_again(self):
        self.machine.names["web.example.org"] = ["198.51.100.20", fakerun.SERVER_ADDRESS]
        machine = self.machine

        class Fixing(fakerun.FakeIO):
            def warn(self, text=""):
                super().warn(text)
                machine.names["web.example.org"] = ["198.51.100.20"]

        found, io, _ = self.web({}, io=Fixing({"Website name": "web.example.org", "Press Enter to look again": ""}))
        self.assertEqual(found, ("web.example.org", True))
        self.assertIn("at Cloudflare: 198.51.100.20; not: %s" % fakerun.SERVER_ADDRESS, io.text())
        self.assertEqual(len(self.machine.ran("resolvectl", "flush-caches")), 2)

    def test_name_without_address_names_this_server_and_takes_another_name(self):
        found, io, _ = self.web({"Website name": "none.example.org", "Press Enter to look again": "web.example.org"})
        self.assertEqual(found[0], "web.example.org")
        self.assertIn("none.example.org has no address yet. Point it at this server (%s)" % fakerun.SERVER_ADDRESS,
                      io.text())

    def test_addresses_the_internet_cannot_reach_are_ignored(self):
        self.machine.names["web.example.org"] = ["127.0.1.1", "198.51.100.20"]
        self.assertEqual(self.web({"Website name": "web.example.org"})[0], ("web.example.org", True))
        self.machine.names["home.example.org"] = ["10.1.2.3"]
        _, io, _ = self.web({"Website name": "home.example.org", "Press Enter to look again": "web.example.org"})
        self.assertIn("only addresses the internet cannot reach (10.1.2.3)", io.text())
        for text in ("127.0.1.1", "10.1.2.3", "192.168.1.1", "fe80::1", "::1"):
            self.assertFalse(fakerun.REAL_USABLE(ipaddress.ip_address(text)), text)
        self.assertTrue(fakerun.REAL_USABLE(ipaddress.ip_address("1.1.1.1")))

    def test_a_failed_lookup_is_told_as_failed(self):
        self.machine.lookup_failures[("web.example.org", "AAAA")] = "Query timed out"
        _, io, _ = self.web({"Website name": "web.example.org", "Press Enter to look again": "plain.example.org"})
        self.assertIn("IPv6 lookup of web.example.org failed", io.text())
        self.assertNotIn("has no address", io.text())

    def test_lookup_does_not_use_the_cache_or_the_hosts_file(self):
        self.web({"Website name": "web.example.org"})
        for argv in self.machine.ran("resolvectl", "query"):
            self.assertIn("--cache=no", argv)
            self.assertIn("--synthesize=no", argv)
        self.assertEqual(self.machine.ran("getent"), [])

    def test_name_other_than_the_existing_site_is_asked_again(self):
        site = checks.Site("f", "web.example.org", "c", "k", "/var/www/x")
        found, io, _ = self.web({"Website name": ["plain.example.org", "web.example.org"]}, site)
        self.assertEqual(found[0], "web.example.org")
        self.assertIn("already holds a site for web.example.org", io.text())

    def dongle(self, answers, web="web.example.org", proxied=True, addresses=(), name=""):
        io = fakerun.FakeIO(answers)
        found = questions.ask_dongle_name(io, self.machine, web, proxied, set(addresses), fakerun.RANGES, name)
        return found, io

    def test_dongle_name_too_long_then_cleaned(self):
        name, _ = self.dongle({"Dongle name": ["d" * 61 + ".org", "'Dongle.Example.ORG.'"]})
        self.assertEqual(name, "dongle.example.org")

    def test_behind_cloudflare_the_website_name_is_refused(self):
        name, io = self.dongle({"Dongle name": ["", "web.example.org", "dongle.example.org"]})
        self.assertEqual(name, "dongle.example.org")
        self.assertIn("Example: dongles.example.com", io.text())

    def test_without_cloudflare_enter_takes_the_website_name(self):
        addresses = questions.look_up(self.machine, "plain.example.org")[0]
        name, io = self.dongle({"Dongle name": ""}, "plain.example.org", False, addresses)
        self.assertEqual(name, "plain.example.org")
        self.assertIn("Press Enter to use the website name (plain.example.org).", io.text())

    def test_long_website_name_says_the_dongle_name_must_be_shorter(self):
        web = "w" * 60 + ".example.org"
        _, io = self.dongle({"Dongle name": "dongle.example.org"}, web)
        self.assertIn("64 or fewer", io.text())

    def test_translated_address_is_accepted_through_the_outside_check(self):
        self.machine.names["dongle.example.org"] = ["1.2.3.4"]
        self.machine.outside = {4: "1.2.3.4"}
        _, io = self.dongle({"Dongle name": "dongle.example.org"})
        self.assertIn("translated", io.text())

    def test_wrong_dongle_name_is_looked_up_again(self):
        self.machine.names["dongle.example.org"] = ["1.2.3.4"]
        for outside, said in (({}, "api.ipify.org"), ({4: "<html>"}, "api.ipify.org"),
                              ({4: "1.2.3.5"}, "does not point at this machine")):
            self.machine.outside = outside
            name, io = self.dongle({"Dongle name": "dongle.example.org",
                                    "Press Enter to look again": "plain.example.org"})
            self.assertEqual(name, "plain.example.org")
            self.assertIn(said, io.text())

    def test_dongle_name_behind_the_orange_cloud(self):
        self.machine.names["orange.example.org"] = ["198.51.100.20"]
        _, io = self.dongle({"Dongle name": "orange.example.org", "Press Enter to look again": "dongle.example.org"})
        self.assertIn("DNS only (grey cloud)", io.text())


class OptionTest(Base):
    def read(self, **given):
        return questions.read_options(self.machine, [22], **given)

    def test_ports(self):
        self.assertEqual(self.read(ports=" '9001,9002' ").fields(), {"broker_port": 9001, "enrol_port": 9002})
        for bad in ("9001", "9001,9001", "443,9002", "22,9002", "0,9002", "a,b"):
            with self.assertRaisesRegex(common.Stop, "--ports", msg=bad):
                self.read(ports=bad)

    def test_server_name(self):
        self.assertEqual(self.read(server_name="my reply").reply_text, "my reply")
        for bad in ("a$b", 'a"b', "a\\b", "x" * 65, ""):
            with self.assertRaisesRegex(common.Stop, "--server-name"):
                self.read(server_name=bad)

    def test_spare(self):
        with tempfile.TemporaryDirectory() as folder:
            good = fakerun.public_line(folder)
        self.assertEqual(self.read(spare="`%s`" % good).spare_key, good)
        for bad in ("AAAA", "not base64!"):
            with self.assertRaisesRegex(common.Stop, "--spare"):
                self.read(spare=bad)

    def test_origin_pull_ca(self):
        with tempfile.TemporaryDirectory() as folder:
            cert, key = fakerun.make_pair(folder)
        self.machine.put("/ca.pem", cert)
        self.machine.put("/no.pem", "nothing\n")
        self.assertEqual(self.read(ca_path=self.machine.path("/ca.pem")).proxy_ca, cert)
        for bad in (self.machine.path("/no.pem"), self.machine.path("/missing.pem")):
            with self.assertRaises(common.Stop):
                self.read(ca_path=bad)

    def test_nothing_given(self):
        self.assertEqual(self.read().fields(), {})


class ValueTest(Base):
    def test_password_typed_twice_and_never_cleaned(self):
        odd = "' `correct horse` \""
        io = fakerun.FakeIO({"User name": ["no", "\"boss\""], "E-mail address": " `Boss@Example.org` ",
                             "Password": ["short", odd, odd], "The same again": ["something else!!", odd]})
        self.assertEqual(questions.ask_admin(io), ("boss", "boss@example.org", odd))


class CertificateTest(Base):
    def setUp(self):
        super().setUp()
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)

    def fault(self, cert, key, name="web.example.org"):
        return questions.check_pair(self.machine, cert, key, name)

    def test_good_pair(self):
        self.assertIsNone(self.fault(*fakerun.make_pair(self.folder.name)))

    def test_refused_pairs(self):
        cert, key = fakerun.make_pair(self.folder.name)
        _, other = fakerun.make_pair(self.folder.name)
        self.assertIn("does not belong", self.fault(cert, other))
        self.assertIn("passphrase", self.fault(*fakerun.make_pair(self.folder.name, passphrase="secret words")))
        self.assertIn("does not name", self.fault(cert, key, "other.example.org"))
        # openssl answers -checkend 0 with a failure once the end date has passed.
        self.machine.fail[("openssl", "x509", "-noout", "-checkend")] = common.Result(1, "Certificate will expire\n")
        self.assertIn("expired", self.fault(cert, key))

    def test_way_2_is_not_offered_beside_a_limited_port_80_allow(self):
        rules = [firewall.parse_rule("ufw allow from 198.51.100.0/24 to any port 80 proto tcp")]
        addresses = questions.look_up(self.machine, "plain.example.org")[0]
        self.assertFalse(questions.http80_possible(rules, addresses))
        self.assertTrue(questions.http80_possible([], addresses))
        self.assertTrue(questions.http80_possible([firewall.parse_rule("ufw allow 80/tcp")], addresses))

    def certificate(self, answers, rules=(), a=None):
        a = a or common.Answers(web_name="plain.example.org")
        io = fakerun.FakeIO(answers)
        survey = checks.Survey(rules=[firewall.parse_rule(r) for r in rules])
        record = {}
        addresses = questions.look_up(self.machine, "plain.example.org")[0]
        questions.ask_certificate(io, self.machine, a, survey, addresses, self.machine.root, record)
        return a, io, record

    def test_enter_takes_lets_encrypt_and_asks_the_address_once(self):
        a, io, record = self.certificate({"Certificate (1 or 2)": "",
                                          "E-mail address for Let's Encrypt": "'Me@Example.org'"})
        self.assertEqual((a.cert_way, a.le_email, len(io.asked)), (2, "me@example.org", 2))
        self.assertIn("By choosing it you agree", io.text())
        self.assertIn("https://letsencrypt.org/repository/", io.text())
        self.assertEqual(record, {"cert_from": "le", "le_email": "me@example.org"})

    def test_own_certificate_from_files(self):
        cert, key = fakerun.make_pair(self.folder.name, "plain.example.org")
        self.machine.put("/c.pem", cert)
        self.machine.put("/k.pem", key)
        a, _, record = self.certificate({"Certificate (1 or 2)": " 2 ",
                                         "Paste the certificate": "'%s'\n" % self.machine.path("/c.pem"),
                                         "Paste the private key": "`%s`\n" % self.machine.path("/k.pem")})
        self.assertEqual((a.cert_way, a.cert_pem, a.key_pem), (1, cert, key))
        self.assertEqual((record["cert_from"], record["key_path"]), ("files", self.machine.path("/k.pem")))

    def test_examples_for_lets_encrypt_and_an_own_certificate(self):
        _, io, _ = self.certificate({"Certificate (1 or 2)": "", "E-mail address for Let's Encrypt": "me@example.org"})
        self.assertIn("Example answer: 1", io.text())
        cert, key = fakerun.make_pair(self.folder.name, "plain.example.org")
        _, io, _ = self.certificate({"Certificate (1 or 2)": "2", "Paste the certificate": cert,
                                     "Paste the private key": key})
        self.assertIn("Example answer, as file paths: /root/site.pem for the certificate", io.text())

    def test_port_80_rules_that_rule_lets_encrypt_out_are_named(self):
        cert, key = fakerun.make_pair(self.folder.name, "plain.example.org")
        rule = "ufw allow from 198.51.100.0/24 to any port 80 proto tcp"
        _, io, record = self.certificate({"Paste the certificate": cert, "Paste the private key": key}, [rule])
        self.assertIn(rule, io.text())
        self.assertEqual(record["cert_from"], "pasted")
        self.assertNotIn("PRIVATE KEY", json.dumps(record))


class MailTest(Base):
    ANSWERS = {"SMTP host": "smtp.example.org", "SMTP port": "", "STARTTLS": "", "SMTP user": "me",
               "SMTP password": "pw", "Sender": "'gw@example.org'", "Send a test": " me@example.org "}

    def ask(self, arrived, send):
        io = fakerun.FakeIO(dict(self.ANSWERS, **{"Did it arrive": arrived}))
        return questions.ask_mail_account(io, send), io

    def test_kept_only_on_yes(self):
        mail, _ = self.ask("y", lambda account, to: None)
        self.assertEqual((mail["host"], mail["port"], mail["security"]), ("smtp.example.org", 587, "starttls"))
        self.assertIsNone(self.ask("", lambda account, to: None)[0])

    def test_failed_send_keeps_no_mail(self):
        def send(account, to):
            raise smtplib.SMTPException("refused")
        mail, io = self.ask("y", send)
        self.assertIsNone(mail)
        self.assertIn("test mail failed", io.text())


class SshGuardTest(Base):
    def guard(self, *lines, from_value=fakerun.FROM, active=True):
        a = common.Answers(from_value=from_value)
        survey = checks.Survey(rules=[firewall.parse_rule(line) for line in lines], ufw_active=active)
        questions.ssh_guard(self.machine, a, survey)
        return a

    def test_asks_nothing_and_leaves_ssh_as_it_is(self):
        self.assertEqual(self.guard("ufw allow from 192.0.2.0/24 to any port 22 proto tcp").ssh_sources, [])

    def test_firewall_off_with_rules_for_others_stops(self):
        with self.assertRaisesRegex(common.Stop, "lock you out"):
            self.guard("ufw allow from 203.0.113.0/24 to any port 22 proto tcp", active=False)
        self.guard("ufw allow from 192.0.2.0/24 to any port 22 proto tcp", active=False)
        self.guard("ufw allow 22/tcp", active=False)

    def test_the_port_of_the_own_connection_is_an_ssh_port(self):
        self.machine.established = ["0 0 %s:2222 %s:50000" % (fakerun.SERVER_ADDRESS, fakerun.PERSON)]
        a = self.guard(from_value="%s 50000 %s 2222" % (fakerun.PERSON, fakerun.SERVER_ADDRESS))
        self.assertEqual(a.ssh_ports, [22, 2222])

    def test_mapped_address_is_read_as_ipv4(self):
        self.machine.established = ["0 0 [::ffff:192.0.2.10]:22 [::ffff:%s]:50000" % fakerun.PERSON]
        self.assertEqual(str(questions.peer(self.machine, fakerun.FROM, [22])[0]), fakerun.PERSON)


class PlanTest(Base):
    ONE = "ufw allow from 198.51.100.0/24 to any port 443 proto tcp"

    def setup(self, *lines, **changes):
        a = fakerun.answers(**changes)
        survey = checks.Survey(rules=[firewall.parse_rule(line) for line in lines], ufw_active=True)
        return a, questions.Setup(fakerun.FakeIO(), self.machine, a, survey, root=self.machine.root)

    def test_missing_ranges_are_added_beside_cloudflare_rules_and_listed(self):
        a, setup = self.setup(self.ONE)
        lines = " ".join(setup.firewall_lines(setup.plan()))
        self.assertEqual(a.add_ranges, ["203.0.113.0/24", "2001:db8::/32"])
        self.assertIn("lets these Cloudflare ranges reach port 443: 203.0.113.0/24, 2001:db8::/32", lines)
        self.assertIn("port 443 is open to only Cloudflare", lines)

    def test_any_other_443_rule_stops(self):
        for line in ("ufw allow 443/tcp", "ufw allow from 192.0.2.5 to any port 443 proto tcp",
                     "ufw allow from 198.51.100.7 to any port 443 proto tcp"):
            _, setup = self.setup(line)
            with self.assertRaisesRegex(common.Stop, "not Cloudflare's", msg=line):
                setup.plan()

    def test_without_cloudflare_the_summary_says_anyone(self):
        _, setup = self.setup(proxied=False, proxy_ranges=[], cert_way=2)
        lines = " ".join(setup.firewall_lines(setup.plan()))
        self.assertIn("port 443 is open to anyone, port 80 to anyone", lines)

    def test_every_change_is_listed(self):
        a = fakerun.answers()
        setup = questions.Setup(fakerun.FakeIO(), self.machine, a, checks.Survey(), root=self.machine.root)
        lines = "\n".join(setup.firewall_lines(setup.plan()))
        for said in ("switches the firewall (ufw) on", "adds an allow for SSH on port 22", "opens port 8883 to anyone",
                     "opens port 8884 to anyone", "reach port 80 and 443", "ping", "limits connections",
                     "SSH stays as it is"):
            self.assertIn(said, lines)


class WholeRunTest(Base):
    def setUp(self):
        super().setUp()
        self.machine.quiet_nginx()
        self.machine.names["plain.example.org"] = [fakerun.SERVER_ADDRESS]
        with tempfile.TemporaryDirectory() as folder:
            self.cert, self.key = fakerun.make_pair(folder)
        self.machine.put("/etc/ssl/example/site.crt", self.cert)
        self.machine.put("/etc/ssl/example/site.key", self.key)
        self.survey = checks.survey(self.machine, self.machine.root)

    def answers(self, confirm="y", **more):
        found = dict(SIGN_IN, **{"Website name": "web.example.org", "Dongle name": "dongle.example.org",
                                 "Keep using it?": "", "Type a number": confirm})
        found.update(more)
        return found

    def ask(self, io, **options):
        return questions.ask(io, self.machine, self.survey, fakerun.FROM, root=self.machine.root,
                             options=questions.Options(**options))

    def draft(self):
        return self.machine.get(common.DRAFT)

    def test_four_questions_one_summary_one_confirmation(self):
        io = fakerun.FakeIO(self.answers())
        a = self.ask(io)
        self.assertEqual((a.broker_port, a.enrol_port, a.cert_way, a.cert_pem), (8883, 8884, 1, self.cert))
        self.assertEqual((a.reply_text, a.ssh_sources, a.add_ranges, a.proxy_ca, a.spare_key, a.mail),
                         ("example reply", [], [], "", "", None))
        self.assertEqual(io.asked, ["Website name:", "Dongle name:", "Keep using it? (Y/n)", "User name:",
                                    "E-mail address:", "Password (12 to 128 characters):", "The same again:",
                                    questions.FRESH_PROMPT])
        for prompt in io.asked:
            for word in GONE:
                self.assertNotIn(word.lower(), prompt.lower())
        for number in range(1, 5):
            self.assertIn("Question %d of 4" % number, io.text())
        self.assertEqual(self.machine.effects(), [])

    def test_questions_3_and_4_say_what_they_are_for_and_give_an_example(self):
        io = fakerun.FakeIO(self.answers())
        self.ask(io)
        text = io.text()
        third = text[text.index("Question 3 of 4"):text.index("Question 4 of 4")]
        for said in ("The certificate is what lets browsers connect", "Example answer: y"):   # the one kept
            self.assertIn(said, third)
        fourth = text[text.index("Question 4 of 4"):]
        self.assertIn("This is the administrator of the website. Example: user name owner, e-mail address "
                      "owner@example.com", fourth)

    def test_start_screen_and_summary_text(self):
        io = fakerun.FakeIO(self.answers())
        a = self.ask(io)
        text = io.text()
        for said in ("You need:", "Full (strict)", "behind a router or a provider's firewall", "--spare '<line>'",
                     "1  Website       https://web.example.org",
                     "2  Cloudflare    yes: web.example.org goes through Cloudflare's proxy",
                     "3  Dongles       dongle.example.org, ports 8883 and 8884",
                     "4  Certificate   the one already on this server, valid until %s"
                     % questions.end_date(self.machine, a.cert_pem),
                     "5  Sign-in       boss (administrator), boss@example.org", "6  Firewall",
                     "port 443 is open to only Cloudflare", questions.MODE_NOTE):
            self.assertIn(said, text)

    def test_enter_or_no_stops_with_nothing_changed(self):
        for confirm in ("", "n"):
            with self.assertRaisesRegex(common.Stop, "nothing was changed"):
                self.ask(fakerun.FakeIO(self.answers(confirm)))
            common.remove_file(self.machine.root, common.DRAFT)
        self.assertEqual(self.machine.effects(), [])

    def test_draft_holds_the_answers_but_no_secret(self):
        with self.assertRaises(common.Stop):
            self.ask(fakerun.FakeIO(self.answers("")))
        text = self.draft()
        for said in ("web.example.org", "dongle.example.org", "boss@example.org"):
            self.assertIn(said, text)
        for secret in (PASSWORD, "PRIVATE KEY"):
            self.assertNotIn(secret, text)
        self.assertEqual(os.stat(self.machine.path(common.DRAFT)).st_mode & 0o777, 0o600)

    def test_rerun_asks_only_the_password(self):
        with self.assertRaises(common.Stop):
            self.ask(fakerun.FakeIO(self.answers("")))
        io = fakerun.FakeIO({"Password": PASSWORD, "The same again": PASSWORD, "Type a number": "y"})
        a = self.ask(io)
        self.assertEqual(len(io.asked), 3)
        self.assertEqual((a.web_name, a.dongle_name, a.admin_user), ("web.example.org", "dongle.example.org", "boss"))

    def test_rerun_after_a_confirmed_run_goes_on_with_enter(self):
        self.ask(fakerun.FakeIO(self.answers()))
        io = fakerun.FakeIO({"Password": PASSWORD, "The same again": PASSWORD, "Enter to go on": ""})
        self.assertTrue(self.ask(io).firewall_approved)

    def test_rerun_keeps_a_pasted_certificate_and_asks_its_key(self):
        pasted = self.answers("", **{"Keep using it?": "n", "Paste the certificate": self.cert,
                                     "Paste the private key": self.key})
        with self.assertRaises(common.Stop):
            self.ask(fakerun.FakeIO(pasted))
        self.assertNotIn("PRIVATE KEY", self.draft())
        io = fakerun.FakeIO({"Paste the private key": self.key, "Password": PASSWORD, "The same again": PASSWORD,
                             "Type a number": "y"})
        self.assertEqual(self.ask(io).cert_pem, self.cert)
        self.assertEqual(len(io.asked), 4)

    def test_a_number_changes_that_answer(self):
        self.machine.names["other.example.org"] = [fakerun.SERVER_ADDRESS]
        io = fakerun.FakeIO(self.answers(["3", "1x", "9", "6", "y"],
                                         **{"Dongle name": ["dongle.example.org", "other.example.org"]}))
        a = self.ask(io)
        self.assertEqual(a.dongle_name, "other.example.org")
        self.assertIn("Type a number from 1 to 6", io.text())
        self.assertIn("follows from the answers above", io.text())

    def test_changing_the_website_asks_what_no_longer_fits(self):
        self.survey.site = None
        cert, key = fakerun.make_pair(self.machine.root, "plain.example.org")
        first = {"Website name": ["web.example.org", "plain.example.org"], "Type a number": ["1", "y"],
                 "Dongle name": "dongle.example.org", "Certificate (1 or 2)": "2",
                 "Paste the certificate": [self.cert, cert], "Paste the private key": [self.key, key]}
        a = self.ask(fakerun.FakeIO(dict(SIGN_IN, **first)))
        self.assertEqual((a.web_name, a.proxied, a.proxy_ranges, a.cert_pem), ("plain.example.org", False, [], cert))

    def test_options_are_shown_and_not_changed(self):
        io = fakerun.FakeIO(self.answers(["6", "y"]))
        a = self.ask(io, reply_text="mine", ports=(9001, 9002))
        self.assertEqual((a.reply_text, a.broker_port, a.enrol_port), ("mine", 9001, 9002))
        self.assertIn("Server name   mine", io.text())
        self.assertIn("comes from the command line", io.text())

    def test_reply_text_is_web_without_a_quiet_server(self):
        self.survey.quiet_reply = None
        self.assertEqual(self.ask(fakerun.FakeIO(self.answers())).reply_text, "web")

    def test_port_used_by_ssh_stops_with_the_hint(self):
        self.survey.ssh_ports = [8883]
        with self.assertRaisesRegex(common.Stop, "--ports"):
            self.ask(fakerun.FakeIO({}))

    def test_origin_pull_ca_needs_cloudflare(self):
        self.survey.site = None
        with self.assertRaisesRegex(common.Stop, "only for a website behind Cloudflare"):
            self.ask(fakerun.FakeIO({"Website name": "plain.example.org"}), proxy_ca=self.cert)


if __name__ == "__main__":
    unittest.main()
