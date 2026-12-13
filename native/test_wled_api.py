#!/usr/bin/env python3
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
import subprocess
import threading

states=[]
class Handler(BaseHTTPRequestHandler):
    def log_message(self,*_): pass
    def reply(self,obj):
        b=json.dumps(obj).encode();self.send_response(200);self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
    def do_GET(self):
        assert self.path=='/json/info';self.reply({'name':'WLED-test','ver':'0.14.0','leds':{'count':70}})
    def do_POST(self):
        assert self.path=='/json/state';states.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))));self.reply({'success':True})
server=HTTPServer(('127.0.0.1',18080),Handler);thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
try:
    subprocess.run(['./test_wled_api'],check=True)
    assert states==[{'on':True,'bri':255,'lor':0,'live':False},{'on':False}]
finally:
    server.shutdown();server.server_close()
