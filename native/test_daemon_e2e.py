#!/usr/bin/env python3
import json
import os
import socket
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from urllib.request import Request, urlopen

ROOT=Path(__file__).resolve().parents[1]
NATIVE=Path(__file__).resolve().parent/'oc-wled-native'
STATUS={
 'webhooks':{'state':'ready'},
 'print_stats':{'state':'printing','filament_used':5.0},
 'virtual_sdcard':{'progress':0.42},
 'toolhead':{'homed_axes':'xyz','extruder':'extruder','position':[100,100,0]},
 'motion_report':{'live_position':[100,100,0],'live_velocity':0},
 'heater_bed':{'temperature':60,'target':0},
 'led chamber_led':{'color_data':[[0.1,0.2,0.3,0.4]]},
 'extruder':{'temperature':210,'target':210},
}
GCODE=[];WLED_STATES=[];UDP=[]
class MoonHandler(BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def reply(self,obj):
  b=json.dumps(obj).encode();self.send_response(200);self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
 def do_GET(self):
  if self.path=='/printer/objects/list':self.reply({'result':{'objects':list(STATUS)}})
  elif self.path.startswith('/printer/objects/query?'):self.reply({'result':{'status':STATUS}})
  else:self.send_error(404)
 def do_POST(self):
  GCODE.append(self.rfile.read(int(self.headers.get('Content-Length','0'))).decode());self.reply({'result':{}})
class WledHandler(BaseHTTPRequestHandler):
 def log_message(self,*_):pass
 def reply(self,obj):
  b=json.dumps(obj).encode();self.send_response(200);self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
 def do_GET(self):self.reply({'name':'WLED-e2e','ver':'0.14.0','leds':{'count':65}})
 def do_POST(self):WLED_STATES.append(json.loads(self.rfile.read(int(self.headers.get('Content-Length','0')))));self.reply({'success':True})

def serve(http):
 t=threading.Thread(target=http.serve_forever,daemon=True);t.start();return t

def api(port,path,method='GET',data=None):
 b=None if data is None else json.dumps(data).encode();r=Request(f'http://127.0.0.1:{port}{path}',data=b,method=method,headers={'Content-Type':'application/json'})
 with urlopen(r,timeout=3) as x:return json.loads(x.read()) if 'json' in x.headers.get('Content-Type','') else x.read()

moon=HTTPServer(('127.0.0.1',17125),MoonHandler);wled=HTTPServer(('127.0.0.1',18080),WledHandler)
serve(moon);serve(wled)
udp=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);udp.bind(('127.0.0.1',21324));udp.settimeout(.2);udp_stop=threading.Event()
def udp_reader():
 while not udp_stop.is_set():
  try:UDP.append(udp.recvfrom(2048)[0])
  except socket.timeout:pass
ut=threading.Thread(target=udp_reader,daemon=True);ut.start()
with tempfile.TemporaryDirectory() as data:
 cfg=json.loads((Path(__file__).with_name('default_config.json')).read_text())
 cfg['moonraker_url']='http://127.0.0.1:17125';cfg['wled']['host']='127.0.0.1';cfg['wled']['led_count']=65
 cfg['engine']['poll_ms']=200;cfg['engine']['poll_carriage_ms']=100
 Path(data,'config.json').write_text(json.dumps(cfg))
 p=subprocess.Popen([str(NATIVE),'--data-dir',data,'--web-dir',str(ROOT/'web'),'--port','18791','--wled-http-port','18080'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
 try:
  deadline=time.time()+5
  while time.time()<deadline:
   try:
    s=api(18791,'/api/status')
    if s['printer']['connected'] and s['wled']['ok'] and GCODE:break
   except Exception:time.sleep(.1)
   time.sleep(.1)
  assert s['printer']['connected'] and s['printer']['print_state']=='printing'
  assert s['wled']['ok'] and s['wled']['count']==65
  assert GCODE and 'WHITE%3D0' in GCODE[0], (GCODE, s, list(Path(data).iterdir()))
  assert any('RED%3D0' in x for x in GCODE), GCODE
  assert Path(data,'chamber_led_state.json').exists()
  STATUS['print_stats']['state']='standby'
  deadline=time.time()+5
  while time.time()<deadline and not any('RED%3D0.10000' in x for x in GCODE):time.sleep(.1)
  assert any('RED%3D0.10000' in x for x in GCODE)
  assert not Path(data,'chamber_led_state.json').exists()
  assert WLED_STATES and WLED_STATES[0]['on'] is True
  assert UDP and UDP[0][0:2]==bytes((4,255))
  print('native daemon E2E: Moonraker, chamber LED save/off/restore, WLED JSON+UDP, status API passed')
 finally:
  p.terminate();p.wait(timeout=5)
  moon.shutdown();wled.shutdown();udp_stop.set();ut.join(timeout=2);udp.close()
