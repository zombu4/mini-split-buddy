# Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
# The command lines of setup/install, setup/upgrade and the msb-* programs. Each program file only names itself here.
import argparse
import os
import shutil
import sys
import tempfile

from . import backup, checks, common, firewall, maintain, questions, ssh, steps, upgrade
from .common import Stop


class PrintIO:
    """For a program run by a timer or another program: it can tell, not ask."""

    def say(self, text=""):
        print(text, flush=True)

    def warn(self, text=""):
        """A problem: the same line, no colour (a log or a pipe reads it)."""
        print(text, flush=True)

    good = warn
    bad = warn

    def drop_typed(self):
        """Nothing can have been typed."""

    def entered(self):
        """Nobody is there to wait for."""
        return True

    def ask(self, prompt):
        raise Stop("this needs a person at a terminal: %s" % prompt)

    secret = ask


def terminal():
    """The questions' terminal where there is one, else PrintIO."""
    try:
        return questions.TtyIO()
    except Stop:
        return PrintIO()


def need_root():
    if os.geteuid() != 0:
        raise Stop("run this with sudo")


def parser(name, *arguments):
    p = argparse.ArgumentParser(prog=name, allow_abbrev=False)
    for words, options in arguments:
        p.add_argument(*words, **options)
    return p


def arg(*words, **options):
    return words, options


# ---- install --------------------------------------------------------------------------------------------------------

def resume(io, runner, root, package, args, broker_setup=None):
    """A run that was cut: the answers are stored, the manifest says what is the installer's own. The stored answers
    are shown in the same summary as before; Enter goes on. Nothing is looked up again unless the person changes an
    answer."""
    manifest = common.Manifest(common.path(root, common.MANIFEST))
    if manifest.has("state", "finished"):
        raise Stop("the gateway is installed already: upgrade it with 'sudo msb-upgrade'")
    a = common.load_answers(root)
    if args.from_value:
        a.from_value = args.from_value
    options = options_of(runner, a.ssh_ports, args)
    questions.same_options(options, a)
    first = steps.resume_point(manifest)
    io.say("Going on from step %d of %d." % (first, len(steps.STEPS)))
    ctx = steps.Run(answers=a, runner=runner, root=root, io=io, package=package, manifest=manifest)
    if first <= 3 and checks.installed(runner, "mariadb-server"):
        maintain.database_login(ctx)          # asked again, before the first change
    survey = checks.Survey(ssh_ports=list(a.ssh_ports))
    if first <= 7:
        survey.rules = firewall.status(runner)
        survey.ufw_active = firewall.active(runner)
    if first <= 2:
        questions.ssh_guard(runner, a, survey)
    if first <= 6 and checks.installed(runner, "nginx"):
        survey.site = checks.holding_site(runner, root)
    restore = os.path.isdir(common.path(root, common.RESTORE_DIR))
    setup = questions.Setup(io, runner, a, survey, root=root, manifest=manifest, restore=restore, resumed=True,
                            package=package, options=options)
    setup.confirm()
    steps.store_answers(root, a)
    return steps.run(a, runner, root=root, package=package, io=io, broker_setup=broker_setup)


def options_of(runner, ssh_ports, args):
    """The command line's options, checked."""
    return questions.read_options(runner, ssh_ports, args.ports, args.server_name, args.origin_pull_ca, args.spare)


def stop_unclean(io, failed):
    if failed:
        for line in failed:
            io.warn(line)
        raise Stop("this server is not clean enough for the gateway: nothing was changed")


def clean_or_stop(io, runner, root, dongle_ports=checks.DONGLE_PORTS):
    survey = checks.survey(runner, root, dongle_ports)
    stop_unclean(io, survey.failed)
    return survey


def restore_install(io, runner, root, package, args, broker_setup=None):
    """--restore: a fresh server is made from a backup. The backup gives the data, the keys and the answers; the code,
    the update key and the manifest are this release's own."""
    survey = clean_or_stop(io, runner, root, dongle_ports=())     # the backup says which ports; looked at below
    folder = tempfile.mkdtemp(prefix="msb-restore-")      # root's alone (0700)
    try:
        backup.unpack(args.restore, folder, steps.package_version(package))
        a = backup.stored_answers(folder)
        a.from_value = args.from_value or ""
        a.ssh_ports = list(survey.ssh_ports)
        options = options_of(runner, a.ssh_ports, args)
        questions.same_options(options, a)
        # The backup fixes the dongle ports (--ports cannot move them), so the program on one of them has to go.
        stop_unclean(io, ["%s\n    What to do: Stop that program; the backup's dongles need this port." % line
                          for line in checks.check_taken(runner, (a.broker_port, a.enrol_port))])
        if survey.site and questions.clean_name(survey.site.server_name) != a.web_name:
            raise Stop("The web server here holds a site for %s, not for %s. Nothing was changed."
                       % (survey.site.server_name, a.web_name))
        a.proxy_ranges = questions.fetch_ranges(runner) if a.proxied else []
        a.add_ranges, a.firewall_approved = [], []          # this machine's firewall was never confirmed
        questions.ssh_guard(runner, a, survey)
        if survey.db_needs_login:
            a.db_admin = questions.ask_db_login(io, runner)
        questions.Setup(io, runner, a, survey, root=root, restore=True, options=options).confirm()
        return steps.run(a, runner, root=root, restore=folder, package=package, io=io, broker_setup=broker_setup)
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def install(argv, package, runner=None, root="/", io=None, broker_setup=None):
    args = parser("install",
                  arg("--from", dest="from_value", default="", help="your SSH_CONNECTION"),
                  arg("--restore", help="a backup archive"),
                  arg("--ports", help="<broker>,<sign-up>: the dongle ports, where 8883 and 8884 are taken"),
                  arg("--server-name", help="what the web server calls itself in its replies"),
                  arg("--origin-pull-ca", help="CA file of Cloudflare's Authenticated Origin Pulls"),
                  arg("--spare", help="the public line of a spare server key"),
                  arg("--uninstall", action="store_true", help="remove an install, finished or not")).parse_args(argv)
    runner = runner or common.Runner()
    io = io or questions.TtyIO()
    installed = os.path.exists(common.path(root, common.MANIFEST))
    if args.uninstall:
        if not installed:
            raise Stop("there is nothing to uninstall here")
        return maintain.uninstall(maintain.installed_run(runner, root, io, package, broker_setup, finished=False))
    if installed:
        return resume(io, runner, root, package, args, broker_setup)
    if args.restore:
        return restore_install(io, runner, root, package, args, broker_setup)
    # The options come first: the clean check has to know which ports the dongles are to have.
    options = options_of(runner, checks.ssh_ports(runner), args)
    survey = clean_or_stop(io, runner, root, options.ports or checks.DONGLE_PORTS)
    answers = questions.ask(io, runner, survey, args.from_value, root=root, options=options)
    return steps.run(answers, runner, root=root, package=package, io=io, broker_setup=broker_setup)


# ---- the msb-* programs -----------------------------------------------------------------------------------------------

def msb_backup(argv, package):
    parser("msb-backup").parse_args(argv)
    ctx = maintain.installed_run(package=package, io=PrintIO())
    ctx.say("Backup written: %s" % backup.make(ctx.runner, ctx.root))


def msb_restore(argv, package):
    args = parser("msb-restore", arg("archive")).parse_args(argv)
    ctx = maintain.installed_run(package=package, io=questions.TtyIO())
    maintain.database_login(ctx)
    with tempfile.TemporaryDirectory(prefix="msb-restore-") as folder:
        version = backup.unpack(args.archive, folder, backup.installed_version(ctx.root))
        if not questions.yes(ctx.io, "Replace this server's accounts, dongles, keys and settings with the backup of "
                                     "server %s?" % version):
            raise Stop("nothing was changed")
        ctx.say("The present state first: %s" % backup.make(ctx.runner, ctx.root))
        backup.restore_here(ctx, folder)
    ctx.say("Restored.")


def msb_newkey(argv, package):
    args = parser("msb-newkey",
                  arg("--spare", help="the public line of a new spare key"),
                  arg("--install", help="the spare's private key file: it becomes the server's key"),
                  arg("--replace", help="a private key file no dongle holds: every dongle has to be linked again"),
                  ).parse_args(argv)
    if args.spare is None and args.install is None and args.replace is None:
        raise Stop("give --spare '<line>', --install <key file> or --replace <key file>")
    if args.install and args.replace:
        raise Stop("give --install or --replace, not both")
    ctx = maintain.installed_run(package=package, io=terminal())
    if args.replace:
        maintain.install_key(ctx, args.replace, args.spare, unprovisioned=True)
    elif args.install:
        maintain.install_key(ctx, args.install, args.spare)
    else:
        maintain.set_spare(ctx, args.spare)


def msb_mail(argv, package):
    args = parser("msb-mail", arg("--off", action="store_true", help="remove the mail account")).parse_args(argv)
    ctx = maintain.installed_run(package=package, io=terminal())
    maintain.set_mail(ctx, off=args.off)


def msb_ssh_limit(argv, package):
    args = parser("msb-ssh-limit",
                  arg("--from", dest="from_value", required=True, help='"$SSH_CONNECTION"'),
                  arg("sources", nargs="+")).parse_args(argv)
    # Run as the installer's last step, before the install is marked finished.
    ctx = maintain.installed_run(package=package, io=PrintIO(), finished=False)
    maintain.limit_ssh(ctx, args.from_value, args.sources)


def msb_cert(argv, package, ctx=None):
    args = parser("msb-cert", arg("--origin-pull-ca", help="a CA file of Authenticated Origin Pulls, or none")
                  ).parse_args(argv)
    ctx = ctx or maintain.installed_run(package=package, io=questions.TtyIO())
    if args.origin_pull_ca is None:
        maintain.replace_certificate(ctx)
    else:
        maintain.set_origin_ca(ctx, args.origin_pull_ca)


def msb_certcheck(argv, package):
    parser("msb-certcheck").parse_args(argv)
    maintain.check_certificate(maintain.installed_run(package=package, io=PrintIO()))


def msb_ranges(argv, package):
    args = parser("msb-ranges", arg("--apply", action="store_true")).parse_args(argv)
    ctx = maintain.installed_run(package=package, io=terminal() if args.apply else PrintIO())
    maintain.check_ranges(ctx, apply=args.apply)


def msb_upgrade(argv, package, execute=os.execv, ctx=None):
    args = parser("msb-upgrade",
                  arg("version", nargs="?", help="X.Y.Z or X.Y.Z-rcN; without it the newest release"),
                  arg("--archive", help="a local msb-server archive, its signature beside it as <archive>.sig")
                  ).parse_args(argv)
    ctx = ctx or maintain.installed_run(package=package, io=terminal())
    # Held from before the installed version is read until the new version's program has it: two upgrades at once
    # would work on the same folders.
    with common.exclusive(ctx.root) as lock:
        own = backup.installed_version(ctx.root)
        with tempfile.TemporaryDirectory(prefix="msb-upgrade-") as folder:
            if args.archive:
                archive, sig = args.archive, args.archive + ".sig"
            else:
                named = args.version
                if named:
                    try:
                        upgrade.version_key(named)
                    except ValueError:
                        raise Stop("not a server version: %s" % named)
                else:
                    named = upgrade.pick_release(upgrade.release_pages(ctx.runner))
                    if not named:
                        raise Stop("there is no server release to take")
                    upgrade.check_newer(named, own)
                archive, sig = upgrade.download(ctx.runner, named, folder)
            version = upgrade.verify(archive, sig, ctx.path(common.UPDATE_KEY), ctx.runner)
            upgrade.check_newer(version, own)
            if args.version and version != args.version:
                raise Stop("the archive holds version %s, not %s" % (version, args.version))
            new = upgrade.unpack(archive, version, ctx.root)
        ctx.say("Verified server %s." % version)
        common.leave_lock(lock)
        try:
            execute("/usr/bin/python3", ["python3", "-I", os.path.join(new, "setup", "upgrade"), "--from", own])
        finally:
            os.environ.pop(common.LOCK_ENV, None)      # reached only where this process goes on


def run_upgrade(argv, package, ctx=None):
    """setup/upgrade of the new version."""
    args = parser("upgrade", arg("--from", dest="old", required=True)).parse_args(argv)
    ctx = ctx or maintain.installed_run(package=package, io=terminal())
    version = steps.package_version(package)
    maintain.database_login(ctx)
    told = upgrade.Told(ctx.root, version)
    upgrade.apply(
        ctx, version, args.old,
        confirm_file=lambda name: told.answer("files", name, lambda: questions.yes(
            ctx.io, "%s was changed by hand. Replace it (a copy is kept)?" % name)),
        confirm_rule=lambda text: told.answer("rules", text, lambda: questions.yes(
            ctx.io, "This version wants a new firewall opening: %s. Add it?" % text)),
        make_backup=lambda: backup.make(ctx.runner, ctx.root),
        restore_database=lambda archive: backup.load_dump(ctx, archive),
        done=told.forget)


def msb_uninstall(argv, package):
    parser("msb-uninstall").parse_args(argv)
    maintain.uninstall(maintain.installed_run(package=package, io=questions.TtyIO(), finished=False))


def msb_release(argv, package):
    p = parser("msb-release", arg("dongle", nargs="?", help="its MAC address or 32 character name"),
               arg("--account", help="the user name whose dongles are listed, to release one of them"))
    args = p.parse_args(argv)
    if (args.dongle is None) == (args.account is None):
        p.error("give a dongle, or --account with a user name")
    ctx = maintain.installed_run(package=package, io=questions.TtyIO())
    maintain.database_login(ctx)
    if args.account is None:
        maintain.release(ctx, args.dongle)
    else:
        maintain.release_account(ctx, args.account)


def msb_signup(argv, package):
    args = parser("msb-signup", arg("what", choices=("on", "off", "status"))).parse_args(argv)
    ctx = maintain.installed_run(package=package, io=terminal())
    maintain.database_login(ctx)
    maintain.signup_switch(ctx, args.what)


def msb_totp(argv, package):
    parser("msb-totp", arg("what", choices=("off",))).parse_args(argv)
    ctx = maintain.installed_run(package=package, io=terminal())
    maintain.database_login(ctx)
    maintain.totp_off(ctx)


def msb_ssh_harden(argv, package):
    args = parser("msb-ssh-harden",
                  arg("--from", dest="from_value", required=True, help='"$SSH_CONNECTION"')).parse_args(argv)
    ctx = maintain.installed_run(package=package, io=PrintIO())
    with common.exclusive(ctx.root):
        done = ssh.harden(ctx, ssh.login_user(), args.from_value)
    if not done:
        raise Stop("password sign-in is still allowed")


PROGRAMS = {
    "msb-release": msb_release, "msb-signup": msb_signup, "msb-totp": msb_totp, "msb-ssh-harden": msb_ssh_harden,
    "msb-backup": msb_backup, "msb-restore": msb_restore, "msb-newkey": msb_newkey, "msb-mail": msb_mail,
    "msb-ssh-limit": msb_ssh_limit, "msb-cert": msb_cert, "msb-certcheck": msb_certcheck, "msb-ranges": msb_ranges,
    "msb-upgrade": msb_upgrade, "msb-uninstall": msb_uninstall, "upgrade": run_upgrade, "install": install,
}


def main(name, argv, program_file):
    """Runs one program; a Stop is its message and exit code 1."""
    package = os.path.dirname(os.path.dirname(os.path.realpath(program_file)))
    try:
        need_root()
        PROGRAMS[name](argv, package)
    except Stop as stop:
        # A stop in bold red on a terminal that shows colour (not where NO_COLOR is set), plain otherwise.
        text = "%s: %s" % (name, stop)
        if sys.stderr.isatty() and not os.environ.get("NO_COLOR") and os.environ.get("TERM") != "dumb":
            text = "\033[1;31m%s\033[0m" % text
        print(text, file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        print("\n%s: stopped" % name, file=sys.stderr)
        sys.exit(130)
