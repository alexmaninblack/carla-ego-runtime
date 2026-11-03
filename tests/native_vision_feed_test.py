"""Owner-only local feed units; synthetic DTO, no simulator or credentials."""
import importlib.util
import json
from pathlib import Path
import socket
import tempfile
import threading
import itertools
import subprocess
import select
import sys
import unittest
from unittest.mock import patch
import io

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('native_vision_feed',ROOT/'tools/native_vision_feed.py')
feed=importlib.util.module_from_spec(spec);spec.loader.exec_module(feed)
SOURCE='00000000-0000-4000-8000-000000000001'


class NativeFeedTests(unittest.TestCase):
    def test_real_pipe_deadline_closes_blocked_reply_without_restart_or_old_replay(self):
        # Synthetic long JSON only: no camera/model data or native UI. Exercise
        # the unchanged real producer and OS pipe, not a mocked select result.
        code='''import importlib.util,sys
from pathlib import Path
spec=importlib.util.spec_from_file_location('feed',Path(sys.argv[1]))
feed=importlib.util.module_from_spec(spec);spec.loader.exec_module(feed)
source='00000000-0000-4000-8000-000000000001'
value=feed.unavailable(source);value['image']={'syntheticPadding':'x'*262144}
feed.read=lambda *_:dict(value)
sys.argv=['feed','--socket','/nonexistent-unit/s','--source-id',source,'--pull']
raise SystemExit(feed.entry())
'''
        for blocked in (False,True):
            child=subprocess.Popen([sys.executable,'-I','-B','-c',code,str(ROOT/'tools/native_vision_feed.py')],
                stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            try:
                child.stdin.write(b'next\n');child.stdin.flush()
                if blocked:
                    self.assertEqual(child.wait(timeout=3),1)
                    partial=child.stdout.read()
                    self.assertTrue(0<len(partial)<262144)
                    self.assertNotIn(b'\n',partial)
                    diagnostics=child.stderr.read().decode()
                    self.assertTrue(diagnostics.endswith('VISION_FEED_FAILURE WRITE_DEADLINE errno=0\n'))
                    self.assertRegex(diagnostics.splitlines()[0],r'^VISION_FEED_TRANSFER phase=(CHECK|WAIT|WRITE) sent=\d+ total=\d+ writes=\d+ waitUs=\d+ writeUs=\d+ elapsedUs=\d+$')
                    self.assertLess(len(diagnostics),300)
                else:
                    self.assertTrue(select.select([child.stdout],[],[],2)[0])
                    reply=child.stdout.readline()
                    self.assertTrue(reply.endswith(b'\n'));self.assertGreater(len(reply),262144)
                    self.assertEqual(len(json.loads(reply)['image']['syntheticPadding']),262144)
                    child.stdin.close();self.assertEqual(child.wait(timeout=3),0)
                    self.assertEqual(child.stderr.read(),b'')
            finally:
                if child.poll() is None:child.terminate();child.wait(timeout=3)
                if not child.stdin.closed:child.stdin.close()
                child.stdout.close();child.stderr.close()

    def test_terminal_diagnostics_are_closed_bounded_and_contain_no_exception_values(self):
        for stage in ('WRITE_DEADLINE','PIPE_CLOSED','PRIVATE_PACKET_PATH'):
            output=io.StringIO()
            with patch.object(feed.sys,'stderr',output):self.assertEqual(feed.failure(stage,123456789),1)
            self.assertLess(len(output.getvalue()),90);self.assertNotIn('PRIVATE_PACKET_PATH',output.getvalue())
            self.assertNotIn('123456789',output.getvalue())
        output=io.StringIO()
        with patch.object(feed.sys,'stderr',output),patch.object(feed,'main',side_effect=OSError(32,'PRIVATE_MESSAGE')):
            self.assertEqual(feed.entry(),1)
        self.assertEqual(output.getvalue(),'VISION_FEED_FAILURE IO errno=32\n')

    def test_blocked_output_keeps_original_deadline_and_reports_its_terminal_stage(self):
        output=io.StringIO();feed.STOP=False
        with patch.object(feed.sys,'argv',['feed','--socket','/nonexistent-unit/s','--source-id',SOURCE]),patch.object(feed.sys,'stderr',output),patch.object(feed.os,'set_blocking'),patch.object(feed,'read',return_value=feed.unavailable(SOURCE)),patch.object(feed.select,'select',return_value=([],[],[])):
            self.assertEqual(feed.main(),1)
        self.assertEqual(feed.WRITE_BUDGET,.1);self.assertTrue(output.getvalue().endswith('VISION_FEED_FAILURE WRITE_DEADLINE errno=0\n'))

    def request(self,transform=lambda v:v,mode=0o600,clock=None):
        with tempfile.TemporaryDirectory(prefix='vf-') as root:
            root=Path(root);root.chmod(0o700);path=root/'s'
            listener=socket.socket(socket.AF_UNIX);self.addCleanup(listener.close);listener.bind(str(path));path.chmod(mode);listener.listen(1);listener.settimeout(.5)
            def server():
                try:client,_=listener.accept()
                except socket.timeout:return
                with client:
                    request=json.loads(client.recv(4096))
                    self.assertEqual(set(request),{'schemaVersion','action','requestId'});self.assertEqual(request['action'],'vision-display')
                    value=dict(schemaVersion=1,requestId=request['requestId'],result='ACCEPTED',display=feed.unavailable(SOURCE))
                    data=transform(value);client.sendall((json.dumps(data) if isinstance(data,dict) else data).encode()+b'\n')
            worker=threading.Thread(target=server);worker.start()
            try:return feed.read(path,SOURCE,**({'clock':clock} if clock else {}))
            finally:worker.join(timeout=2);self.assertFalse(worker.is_alive())

    def test_exact_owner_only_unavailable_projection(self):self.assertEqual(self.request(),feed.unavailable(SOURCE))
    def test_response_identity_duplicates_and_extra_members_fail_closed(self):
        for change in (lambda v:dict(v,requestId='other'),lambda v:dict(v,extra=True),
            lambda v:'{"schemaVersion":1,'+json.dumps(v)[1:],lambda v:dict(v,display=dict(v['display'],sourceId='other'))):
            with self.assertRaises(ValueError):self.request(change)
    def test_public_socket_is_not_read(self):
        with self.assertRaises(ValueError):self.request(mode=0o666)
    def test_delayed_read_cannot_refresh_capture_age(self):
        def change(v):v['display']['captureAgeMs']=999;return v
        ticks=itertools.count()
        self.assertEqual(self.request(change,clock=lambda:next(ticks)*.01),feed.unavailable(SOURCE,'RESULT_STALE'))
        # Absolute age is also rechecked by the independently compiled native decoder.
        with self.assertRaises(ValueError):self.request(lambda v:dict(v,display=dict(v['display'],captureAgeMs=1001)))

    def test_child_waits_for_each_read_only_request_and_exits_on_eof(self):
        child=subprocess.Popen([sys.executable,'-B',str(ROOT/'tools/native_vision_feed.py'),'--socket','/nonexistent-vision-unit/socket',
            '--source-id',SOURCE,'--pull'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        try:
            self.assertFalse(select.select([child.stdout],[],[],.15)[0])
            child.stdin.write('next\n');child.stdin.flush()
            self.assertTrue(select.select([child.stdout],[],[],2)[0])
            self.assertEqual(json.loads(child.stdout.readline()),feed.unavailable(SOURCE))
            self.assertFalse(select.select([child.stdout],[],[],.3)[0])
            child.stdin.close();self.assertEqual(child.wait(timeout=3),0)
        finally:
            if child.poll() is None:child.terminate();child.wait(timeout=3)
            child.stdout.close();child.stderr.close()


if __name__=='__main__':unittest.main()
