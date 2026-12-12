"""对独立测试实例验证页面及接口无需登录。"""
import http.client
import json
import os
import time

port = int(os.environ.get('TEST_PORT', '8300'))
prefix = os.environ.get('TEST_PREFIX', '/nvr')

def request(path, method='GET', body=None):
    conn = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
    headers = {}
    if body is not None:
        body = json.dumps(body)
        headers['Content-Type'] = 'application/json'
    conn.request(method, prefix + path, body, headers)
    response = conn.getresponse()
    result = response.status, dict(response.getheaders()), response.read()
    conn.close()
    return result

for attempt in range(30):
    try:
        if request('/health')[0] == 200:
            break
    except OSError:
        pass
    time.sleep(0.2)
else:
    raise AssertionError('服务未启动')

status, _, html = request('/')
assert status == 200 and b'./assets/dashboard.js' in html, status
for old_path in ('/tools', '/tools/', '/dashboard', '/dashboard/', '/dashboard/index.html', '/index.html'):
    assert request(old_path)[0] == 404, old_path
assert request('/assets/downloads.js')[0] == 200
assert request('/assets/index.html')[0] == 404
assert request('/snapshots', 'POST', {})[0] == 400
assert request('/snapshots/history', 'POST', {})[0] == 400
assert request('/records/search', 'POST', {})[0] == 400
assert request('/download', 'POST', {})[0] == 400
assert request('/download/fake')[0] == 404
assert request('/manage/devices')[0] == 200
print('PASS: 主页、管理 API 和业务 API 无需登录')
