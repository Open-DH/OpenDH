#!/usr/bin/python
# SPDX-FileCopyrightText: 2026 OpenDH Contributors
# SPDX-License-Identifier: MPL-2.0
"""Developer-provisioned: one loopback request opens the Installer from Home.

It depends on neither the dashboard, the Manager nor the AO launcher, and starts
nothing but that one program.  Python 2.6 and 3.
"""
import os
import subprocess

try:
    from BaseHTTPServer import BaseHTTPRequestHandler, HTTPServer
except ImportError:
    from http.server import BaseHTTPRequestHandler, HTTPServer

PORT = 8897
INSTALLER = "/home/meego/opendh/apps/installer/installer"
LOG = "/tmp/opendh-repair.log"
_children = []


def running():
    for child in list(_children):
        if child.poll() is not None:
            _children.remove(child)
    return bool(_children)


def open_installer():
    if running():
        return "already_running"
    if not os.access(INSTALLER, os.X_OK):
        return "not_installed"
    log = open(LOG, "ab")
    try:
        env = dict(os.environ, DISPLAY=":0", HOME="/home/meego")
        _children.append(subprocess.Popen([INSTALLER], cwd=os.path.dirname(INSTALLER), env=env,
                                          stdout=log, stderr=log, close_fds=True,
                                          preexec_fn=os.setsid))
    except OSError:
        return "start_failed"
    finally:
        log.close()
    return "started"


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/installer":
            self.send_error(404)
            return
        body = (open_installer() + "\n").encode("ascii")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


if __name__ == "__main__":
    HTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
