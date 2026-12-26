# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the real program on a screen that nobody sees, and use it like a person does."""
import atexit
import os
import select
import shutil
import subprocess
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.abspath(os.environ.get('BUILD', os.path.join(HERE, '../build')))
SHIFT, LOCK, CTRL, BUTTON1 = 1, 2, 4, 256


class Screen:
    """A broadwayd of our own, and an empty home for settings and trash."""

    def __init__(self, number):
        self.home = tempfile.mkdtemp(prefix='plainview-test-')
        self.env = dict(os.environ, HOME=self.home, XDG_RUNTIME_DIR=self.home, XDG_DATA_HOME=self.home + '/data',
                        XDG_CONFIG_HOME=self.home + '/config', GDK_BACKEND='broadway',
                        BROADWAY_DISPLAY=f':{number}', GTK_MODULES=os.path.join(BUILD, 'drive.so'),
                        NO_AT_BRIDGE='1', GSETTINGS_BACKEND='memory')
        for name in ('DISPLAY', 'WAYLAND_DISPLAY'):
            self.env.pop(name, None)
        os.makedirs(self.home + '/config')
        self.server = subprocess.Popen(['broadwayd', f':{number}'], env=self.env,
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        atexit.register(self.close)
        time.sleep(.5)

    def close(self):
        self.server.terminate()
        self.server.wait()
        shutil.rmtree(self.home, ignore_errors=True)


class App:
    def __init__(self, screen, *files, env={}, wait=.6, program=None):
        theirs, self.to = os.pipe()
        ours, back = os.pipe()

        def pipes():
            a, b = os.dup(theirs), os.dup(back)
            os.dup2(a, 3)
            os.dup2(b, 4)

        self.errors = tempfile.TemporaryFile()
        self.process = subprocess.Popen([program or os.path.join(BUILD, 'plainview'), *files],
                                        env=dict(screen.env, **env), preexec_fn=pipes,
                                        close_fds=False, stderr=self.errors)
        os.close(theirs)
        os.close(back)
        self.lines = os.fdopen(ours, 'r')
        self.do('state')    # the answer comes when it is up and running
        time.sleep(wait)

    def do(self, *words):
        os.write(self.to, ('\t'.join(str(w) for w in words) + '\n').encode())
        if not select.select([self.lines], [], [], 30)[0]:
            self.process.kill()
            raise TimeoutError(f'no answer to {words}: {self.stderr()}')
        return self.lines.readline().rstrip('\n')

    def key(self, name, state=0, code=0, wait=.05):
        self.do('key', name, state, code)
        time.sleep(wait)

    def mouse(self, what, x, y, button=1, state=0):
        self.do('mouse', what, x, y, button, state)

    def click(self, x, y, wait=.5):
        self.mouse('move', x, y)
        time.sleep(.05)
        self.mouse('press', x, y)
        time.sleep(.03)
        self.mouse('release', x, y, state=BUTTON1)
        time.sleep(wait)

    def shot(self, path, scale=1):
        self.do('shot', path, scale)

    def size(self, w, h, wait=.3):
        self.do('size', w, h)
        time.sleep(wait)

    def state(self):
        """title, visible, width, height, special pointer"""
        title, visible, w, h, cursor = self.do('state').split('\t')
        return title, visible == '1', int(w), int(h), cursor == '1'

    def title(self):
        return self.state()[0]

    def stderr(self):
        self.errors.seek(0)
        return self.errors.read().decode()

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
        self.process.wait()
        os.close(self.to)
        self.lines.close()
