import urllib.request, urllib.error, json
base='http://127.0.0.1:18300'
def call(path, body=None):
 headers={}
 if body is not None: headers['Content-Type']='application/json'
 req=urllib.request.Request(base+path, json.dumps(body).encode() if body is not None else None,headers)
 try:
  with urllib.request.urlopen(req,timeout=10) as response: return response.status, response.read().decode()
 except urllib.error.HTTPError as error: return error.code,error.read().decode()
cases=[('/nvr/health',None,200),('/nvr/snapshots/history',{},400),('/nvr/snapshots/history',{'ip':'127.0.0.1','username':'admin','time':'invalid'},400),('/nvr/download',{'ip':'127.0.0.1','username':'admin','channel':1,'startTime':'2026-01-01 00:00:00','endTime':'2026-01-01 00:01:00','mode':'bad'},400)]
download = {'ip':'127.0.0.1','username':'admin','channel':1,'startTime':'2026-01-01 00:00:00','endTime':'2026-01-01 00:01:00','mode':'mp4'}
cases += [('/nvr/snapshots', {'ip':'127.0.0.1','username':'admin','channel':33,'jpeg_quality':3}, 400),
          ('/nvr/snapshots', {'ip':'127.0.0.1','username':'admin','channel':33,'picture_size':256}, 400),
          ('/nvr/download', {**download, 'stream_type':3}, 400),
          ('/nvr/download', {**download, 'timeout_ms':0}, 400),
          ('/nvr/download', {**download, 'endTime':'2026-01-01 02:00:01'}, 400)]
for path,body,expected in cases:
 status,result=call(path,body)
 assert status == expected, (path,status,result)
 print(path,status)

status, result = call('/nvr/download', {**download, 'mode':None, 'endTime':'2026-01-01 02:00:00'})
assert status == 400, (status, result)
body = dict(download)
body.pop('mode')
body['endTime'] = '2026-01-01 02:00:00'
status, result = call('/nvr/download', body)
assert status == 200 and json.loads(result)['data']['mode'] == 'mp4', (status, result)
print('/nvr/download 两小时默认 MP4', status)
