#!/usr/bin/env python3
"""mqtt_interop.py - checks elk's MQTT broker, publisher and client against independent MQTT stacks (paho-mqtt and mosquitto).

elk's own tests use elk's own MQTT encoder and parser, so they cannot show that another
implementation reads the broker the same way. This script starts elk with an
`(endpoint ... (mqtt))` of a small device and drives it with paho-mqtt (and with the mosquitto
command line tools when they are installed): wildcard subscriptions, retained values on
subscribe, live changes, writes at QoS 0, 1 and 2, the login, and TLS when the build has it. It
prints a check table and exits non-zero on any mismatch.

When the mosquitto broker is installed, elk's publisher remote and its Python client are checked
against it too (login and TLS included); the client checks need libelk (`make lib`).

  python3 -m venv .venv && .venv/bin/pip install 'paho-mqtt==2.1.0'
  .venv/bin/python examples/interop/mqtt_interop.py

ELK_BIN selects the binary (default ./elk); ELK_START_DELAY the seconds to wait after starting it
(default 0.5). See examples/interop/README.md.
"""
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

import paho.mqtt.client as mqtt

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.environ.get("ELK_BIN", "./elk")
DELAY = float(os.environ.get("ELK_START_DELAY", "0.5"))

DEVICE = """
(device "boiler" (id (modbus 1) (mqtt "/boiler")) (endpoints "broker")
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 21.5))
  (point "setpoint" (id (mqtt "/setpoint")) (static 7))
  (point "running" (id (mqtt "/running")) (type bool) (static on))
  (point "serial" (id (mqtt "/serial")) (type string) (length 4) (static "B-100") (access read-only)))
(device "pump" (id (modbus 2) (mqtt "/pump")) (endpoints "broker")
  (point "flow" (id (mqtt "/flow")) (static 3)))
"""

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Elk:
    """One elk process with a broker endpoint (optionally with a login or TLS)."""

    def __init__(self, mqtt_form="(mqtt)", tls=""):
        self.port = free_port()
        self.config = tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False)
        self.config.write('(endpoint "broker" (address "127.0.0.1") (port %d) %s %s)\n%s'
                          % (self.port, mqtt_form, tls, DEVICE))
        self.config.close()
        self.proc = subprocess.Popen([BIN, self.config.name], cwd=ROOT, stdout=subprocess.DEVNULL,
                                     stderr=subprocess.PIPE, text=True)
        time.sleep(DELAY)

    def failed(self):
        """The reason elk did not start, or None while it runs."""
        if self.proc.poll() is None:
            return None
        return self.proc.stderr.read().strip()

    def close(self):
        self.proc.terminate()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.proc.stderr.close()
        os.unlink(self.config.name)


class Client:
    """A paho client that records every message and waits for conditions."""

    def __init__(self, port, user=None, password=None, tls_ca=None, client_id="", clean=True, transport="tcp"):
        self.messages, self.cond, self.rc = [], threading.Condition(), None
        self.qos = []       # of every message, in order
        self.c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id, clean_session=clean, transport=transport)
        self.present = False    # the session-present flag of the CONNACK
        if user is not None:
            self.c.username_pw_set(user, password)
        if tls_ca:
            self.c.tls_set(ca_certs=tls_ca)
        self.c.on_connect = self._connect
        self.c.on_message = self._message
        self.port = port

    def _connect(self, client, userdata, flags, reason_code, properties):
        with self.cond:
            self.rc = reason_code
            self.present = bool(flags.session_present)
            self.cond.notify_all()

    def _message(self, client, userdata, msg):
        with self.cond:
            self.qos.append(msg.qos)
            self.messages.append((msg.topic, msg.payload.decode(), bool(msg.retain)))
            self.cond.notify_all()

    def connect(self, timeout=3.0):
        try:
            self.c.connect("127.0.0.1", self.port, keepalive=30)
        except OSError as exc:
            self.rc = exc
            return False
        self.c.loop_start()
        with self.cond:
            self.cond.wait_for(lambda: self.rc is not None, timeout)
        return self.rc is not None and not isinstance(self.rc, Exception) and not self.rc.is_failure

    def wait(self, predicate, timeout=3.0):
        with self.cond:
            return self.cond.wait_for(lambda: predicate(self.messages), timeout)

    def close(self):
        self.c.loop_stop()
        self.c.disconnect()


def run_main_checks(port):
    sub = Client(port, client_id="interop-sub")
    check("connect and CONNACK", sub.connect())
    sub.c.subscribe("boiler/#", qos=0)
    check("retained values arrive on subscribe, with the retain flag",
          sub.wait(lambda m: {("boiler/temperature", "21.5", True), ("boiler/setpoint", "7", True),
                              ("boiler/running", "true", True), ("boiler/serial", "B-100", True)}
                   <= set(m)))
    sub.messages.clear()
    sub.c.subscribe("+/flow", qos=0)
    check("a + filter matches one level (pump/flow), retained",
          sub.wait(lambda m: ("pump/flow", "3", True) in m))
    sub.messages.clear()
    sub.c.subscribe("nobody/#", qos=0)
    time.sleep(0.4)
    check("a filter that matches no point gets nothing", not sub.messages)

    other = Client(port, client_id="interop-pub")
    other.connect()
    for qos in (0, 1, 2):
        sub.messages.clear()
        value = str(10 + qos)
        info = other.c.publish("boiler/setpoint", value, qos=qos)
        info.wait_for_publish(3)
        check("a publish at QoS %d writes the point and is acknowledged" % qos,
              info.is_published() and sub.wait(lambda m: ("boiler/setpoint", value, False) in m))
    sub.messages.clear()
    other.c.publish("boiler/running", "false", qos=1).wait_for_publish(3)
    check("a bool is written from true/false text", sub.wait(lambda m: ("boiler/running", "false", False) in m))
    sub.messages.clear()
    other.c.publish("boiler/serial", "XXXX", qos=1).wait_for_publish(3)
    time.sleep(0.4)
    check("a read-only point refuses the write (acknowledged, value unchanged)",
          ("boiler/serial", "XXXX", False) not in sub.messages)
    sub.messages.clear()
    other.c.publish("boiler/setpoint", "not-a-number", qos=1).wait_for_publish(3)
    time.sleep(0.4)
    check("a payload of the wrong type is refused", ("boiler/setpoint", "not-a-number", False) not in sub.messages)
    sub.c.unsubscribe("boiler/#")
    time.sleep(0.2)
    sub.messages.clear()
    other.c.publish("boiler/setpoint", "99", qos=0)
    time.sleep(0.4)
    check("nothing arrives after UNSUBSCRIBE", not any(m[0] == "boiler/setpoint" for m in sub.messages))
    for qos in (1, 2):
        sub.c.subscribe("lab/%d/#" % qos, qos=qos)
        time.sleep(0.2)
        sub.messages.clear()
        sub.qos.clear()
        sent = {("lab/%d/%d" % (qos, i), str(i), False) for i in range(40)}
        for topic, payload, _ in sorted(sent):
            other.c.publish(topic, payload, qos=qos).wait_for_publish(3)
        check("40 messages reach a QoS %d subscriber at QoS %d (more than the window of 16)" % (qos, qos),
              sub.wait(lambda m: sent <= set(m)) and set(sub.qos) == {qos})
    away = Client(port, client_id="interop-away", clean=False)
    away.connect()
    away.c.subscribe("away/#", qos=1)
    time.sleep(0.2)
    away.close()
    other.c.publish("away/a", "queued", qos=1).wait_for_publish(3)
    back = Client(port, client_id="interop-away", clean=False)
    check("a persistent session is resumed with what arrived meanwhile",
          back.connect() and back.present and back.wait(lambda m: ("away/a", "queued", False) in m))
    back.close()
    other.close()
    sub.close()

    # A client id that connects again takes the place of the older connection.
    first = Client(port, client_id="same-id")
    first.connect()
    second = Client(port, client_id="same-id")
    second.connect()
    time.sleep(0.5)
    check("a repeated client id closes the older connection", not first.c.is_connected() and second.c.is_connected())
    first.close()
    second.close()


def run_websocket_checks(port):
    ws = Client(port, client_id="interop-ws", transport="websockets")
    check("a client connects over WebSocket", ws.connect())
    ws.c.subscribe("boiler/#", qos=1)
    check("retained values arrive over WebSocket", ws.wait(lambda m: ("boiler/temperature", "21.5", True) in m))
    ws.messages.clear()
    ws.c.publish("boiler/setpoint", "33", qos=2).wait_for_publish(3)
    check("a publish over WebSocket writes the point", ws.wait(lambda m: ("boiler/setpoint", "33", False) in m))
    ws.messages.clear()
    ws.c.subscribe("ws/#", qos=0)
    time.sleep(0.2)
    ws.c.publish("ws/big", "x" * 600, qos=0)
    check("a message longer than 125 bytes crosses both ways", ws.wait(lambda m: ("ws/big", "x" * 600, False) in m))
    plain = Client(port, client_id="interop-ws-plain")
    check("plain MQTT still works on the same port", plain.connect())
    plain.close()
    ws.close()


def run_login_checks(port):
    anonymous = Client(port)
    bad = Client(port, "operator", "wrong")
    good = Client(port, "operator", "s3cret")
    check("a missing login is refused", not anonymous.connect())
    check("a wrong password is refused", not bad.connect())
    check("the right login is accepted", good.connect())
    for c in (anonymous, bad, good):
        c.close()


def run_tls_checks(ca, cert, key):
    server = Elk("(mqtt)", '(tls (certificate "%s") (private-key "%s") (ca-certificate "%s") (require-client-certificate off))'
                 % (cert, key, ca))
    try:
        reason = server.failed()
        if reason and "without TLS" in reason:
            return False
        check("a TLS broker starts", reason is None, reason or "")
        client = Client(server.port, tls_ca=ca)
        check("a TLS client connects and reads a retained value", client.connect() and (
            client.c.subscribe("boiler/temperature") and client.wait(lambda m: ("boiler/temperature", "21.5", True) in m)))
        client.close()
    finally:
        server.close()
    return True


def run_mosquitto_checks(port):
    sub_bin, pub_bin = shutil.which("mosquitto_sub"), shutil.which("mosquitto_pub")
    if not sub_bin or not pub_bin:
        return False
    sub = subprocess.Popen([sub_bin, "-h", "127.0.0.1", "-p", str(port), "-t", "boiler/#", "-v", "-C", "5", "-W", "5"],
                           stdout=subprocess.PIPE, text=True)
    time.sleep(0.5)
    subprocess.run([pub_bin, "-h", "127.0.0.1", "-p", str(port), "-t", "boiler/setpoint", "-m", "42"], check=False, timeout=5)
    try:
        out, _ = sub.communicate(timeout=8)
    except subprocess.TimeoutExpired:
        sub.kill()
        out = sub.communicate()[0]
    check("mosquitto_sub gets the retained values and mosquitto_pub's write",
          "boiler/temperature 21.5" in out and "boiler/setpoint 42" in out, out)
    return True


PUBLISHED = """
(endpoint "e" (address "127.0.0.1") (port %d))
(device "boiler" (id (modbus 1) (mqtt "/boiler"))
  (point "temperature" (id (modbus (holding 0)) (mqtt "/temperature")) (type float32) (static 21.5))
  (point "running" (id (mqtt "/running")) (type bool) (static on)))
"""


class Mosquitto:
    """A mosquitto broker on a free port: anonymous, with a login, or with TLS."""

    def __init__(self, binary, login=None, tls=None, port=0):
        self.binary, self.port = binary, port or free_port()
        self.dir = tempfile.TemporaryDirectory()
        lines = ["listener %d 127.0.0.1" % self.port, "persistence false"]
        if os.name == "posix" and os.geteuid() == 0:
            lines.append("user root")       # or it drops to "mosquitto" and cannot read the files
        if login:
            passwords = os.path.join(self.dir.name, "passwd")
            subprocess.run([shutil.which("mosquitto_passwd"), "-b", "-c", passwords, login[0], login[1]],
                           check=True, stdout=subprocess.DEVNULL)
            lines += ["allow_anonymous false", "password_file %s" % passwords]
        else:
            lines.append("allow_anonymous true")
        if tls:
            lines += ["cafile %s" % tls[0], "certfile %s" % tls[1], "keyfile %s" % tls[2]]
        config = os.path.join(self.dir.name, "mosquitto.conf")
        with open(config, "w") as f:
            f.write("\n".join(lines) + "\n")
        # A copy: the AppArmor profile of the installed binary forbids it to read files under /tmp.
        copy = shutil.copy(binary, os.path.join(self.dir.name, "mosquitto"))
        self.log = os.path.join(self.dir.name, "mosquitto.log")
        with open(self.log, "w") as log:
            self.proc = subprocess.Popen([copy, "-v", "-c", config], stdout=log, stderr=log)
        self._wait()

    def _wait(self, timeout=10.0):
        """Returns once the broker accepts connections."""
        deadline = time.monotonic() + timeout
        while self.proc.poll() is None and time.monotonic() < deadline:
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.2).close()
                return
            except OSError:
                time.sleep(0.05)
        with open(self.log) as log:
            raise RuntimeError("mosquitto did not start on port %d (exit %s): %s"
                               % (self.port, self.proc.poll(), log.read().strip()))

    def close(self):
        self.proc.terminate()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.dir.cleanup()


class Publisher:
    """One elk process whose remote publishes to a broker."""

    def __init__(self, port, options="(mqtt (retain #t))", tls=""):
        self.config = tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False)
        self.config.write('(remote "broker" %s (address "127.0.0.1") (port %d) %s)\n%s'
                          % (options, port, tls, PUBLISHED % free_port()))
        self.config.close()
        self.proc = subprocess.Popen([BIN, self.config.name], cwd=ROOT, stdout=subprocess.DEVNULL,
                                     stderr=subprocess.PIPE, text=True)
        time.sleep(DELAY)

    close = Elk.close
    failed = Elk.failed


def published(port, **kwargs):
    """A connected paho client subscribed to everything the publisher sends to the broker on `port`."""
    client = Client(port, **kwargs)
    client.connect()
    client.c.subscribe("#", qos=0)
    return client


def values_of(port, temperature="21.5"):
    root = "127.0.0.1:%d/boiler/" % port
    return {(root + "temperature", temperature), (root + "running", "true")}


def got(messages, wanted):
    return wanted <= {(topic, payload) for topic, payload, _ in messages}


def run_publisher_checks(binary, tls_files):
    broker = Mosquitto(binary)
    watcher = published(broker.port)
    publisher = Publisher(broker.port)
    try:
        check("publisher: the values reach a mosquitto subscriber",
              watcher.wait(lambda m: got(m, values_of(broker.port)), 8), publisher.failed() or "")
        watcher.close()
        late = published(broker.port)
        check("publisher: with retain the broker keeps them for a later subscriber",
              late.wait(lambda m: got(m, values_of(broker.port))))
        late.close()
        broker.close()
        broker = Mosquitto(binary, port=broker.port)
        again = published(broker.port)
        check("publisher: it connects again and republishes after the broker restarted",
              again.wait(lambda m: got(m, values_of(broker.port)), 15))
        again.close()
    finally:
        publisher.close()
        broker.close()

    broker = Mosquitto(binary, login=("operator", "s3cret"))
    try:
        watcher = published(broker.port, user="operator", password="s3cret")
        for options, expected, name in (
                ('(mqtt (retain #t) (username "operator") (password "wrong"))', False,
                 "publisher: a wrong password publishes nothing"),
                ('(mqtt (retain #t) (username "operator") (password "s3cret"))', True,
                 "publisher: the right login publishes")):
            publisher = Publisher(broker.port, options)
            arrived = watcher.wait(lambda m: got(m, values_of(broker.port)), 8 if expected else 2)
            publisher.close()
            check(name, arrived == expected)
        watcher.close()
    finally:
        broker.close()

    ca, cert, key = tls_files
    broker = Mosquitto(binary, tls=tls_files)
    publisher = Publisher(broker.port, tls='(tls (ca-certificate "%s"))' % ca)
    try:
        reason = publisher.failed()
        if reason and "without TLS" in reason:
            return
        watcher = published(broker.port, tls_ca=ca)
        check("publisher: publishes over TLS", watcher.wait(lambda m: got(m, values_of(broker.port)), 8),
              reason or "")
        watcher.close()
    finally:
        publisher.close()
        broker.close()


def run_client_checks(binary, tls_files):
    """elk's Python client against mosquitto; False when libelk is not there."""
    sys.path.insert(0, os.path.join(ROOT, "python"))
    try:
        import elk
    except (ImportError, OSError, RuntimeError):
        return False

    def mqtt_client(port, **kwargs):
        return elk.Client(address="127.0.0.1", port=port, framing="mqtt", timeout_ms=3000, **kwargs)

    broker = Mosquitto(binary)
    try:
        other = Client(broker.port)
        other.connect()
        other.c.publish("plant/level", "42", qos=1, retain=True).wait_for_publish(3)
        with mqtt_client(broker.port) as client:
            check("client: reads a retained message of mosquitto", client.read(mqtt="plant/level") == 42)
            other.c.subscribe("plant/#")
            time.sleep(0.3)
            client.write(mqtt="plant/setpoint", value=7)
            check("client: its write reaches a subscriber", other.wait(lambda m: got(m, {("plant/setpoint", "7")})))
            with elk.Mailbox() as mailbox:
                client.subscribe("plant/flow", mailbox)
                other.c.publish("plant/flow", "13", qos=1).wait_for_publish(3)
                message = mailbox.receive(3000)
                check("client: a subscription delivers a publish", (message.topic, message.value) == ("plant/flow", 13))
        with mqtt_client(broker.port, retain=True) as client:
            client.write(mqtt="plant/mode", value=2)
        late = Client(broker.port)
        late.connect()
        late.c.subscribe("plant/mode")
        check("client: with retain the broker keeps its write",
              late.wait(lambda m: ("plant/mode", "2", True) in m))
        late.close()
        other.close()
    finally:
        broker.close()

    broker = Mosquitto(binary, login=("operator", "s3cret"))
    try:
        with mqtt_client(broker.port, username="operator", password="s3cret") as client:
            client.write(mqtt="plant/setpoint", value=7)
            check("client: the right login is accepted", True)
        try:
            with mqtt_client(broker.port, username="operator", password="wrong") as client:
                client.write(mqtt="plant/setpoint", value=7)     # the CONNECT goes with the first call
            check("client: a wrong password is refused", False)
        except elk.ElkError as exc:
            check("client: a wrong password is refused", True, str(exc))
    finally:
        broker.close()

    broker = Mosquitto(binary, tls=tls_files)
    try:
        with mqtt_client(broker.port, tls=True, tls_ca_certificate=tls_files[0]) as client:
            client.write(mqtt="plant/setpoint", value=7)
            check("client: writes over TLS", True)
    except elk.ElkError as exc:
        if "without TLS" not in str(exc):
            check("client: writes over TLS", False, str(exc))
    finally:
        broker.close()
    return True


def main():
    started = []
    broker = Elk("(mqtt)")
    started.append(broker)
    try:
        reason = broker.failed()
        if reason:
            print("elk did not start: %s" % reason, file=sys.stderr)
            return 2
        run_main_checks(broker.port)
        mosquitto = run_mosquitto_checks(broker.port)
    finally:
        broker.close()
    web = Elk("(mqtt (websocket #t))")
    try:
        run_websocket_checks(web.port)
    finally:
        web.close()
    secured = Elk('(mqtt (username "operator") (password "s3cret"))')
    try:
        run_login_checks(secured.port)
    finally:
        secured.close()
    tls_files = tuple(os.path.join(ROOT, "tests/tls", name) for name in ("ca.pem", "server.pem", "server.key"))
    tls = run_tls_checks(*tls_files)
    binary = shutil.which("mosquitto") or shutil.which("mosquitto", path="/usr/sbin")
    client = False
    if binary:
        run_publisher_checks(binary, tls_files)
        client = run_client_checks(binary, tls_files)
    width = max(len(name) for name, _, _ in results)
    for name, ok, detail in results:
        print("%-*s  %s" % (width, name, "pass" if ok else "FAIL"))
        if not ok and detail:
            print("    %s" % detail.strip())
    print("mosquitto tools: %s, TLS: %s" % ("run" if mosquitto else "not installed",
                                            "run" if tls else "this build has none"))
    print("mosquitto broker: %s, elk client: %s" % ("run" if binary else "not installed",
                                                  "run" if client else "not run (needs libelk and mosquitto)"))
    failed = [name for name, ok, _ in results if not ok]
    print("all checks passed" if not failed else "%d check(s) failed" % len(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
