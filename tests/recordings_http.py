"""Loopback end-to-end recordings regression with fake HCNetSDK and real FFmpeg.

Usage: python3 tests/recordings_http.py PATH_TO_BINARY SDK_HEADER_DIR SDK_LIBRARY_DIR
Requires g++, ffmpeg with libx264/libx265, and ffprobe.
"""
import json
from datetime import datetime
import os
from pathlib import Path
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen


def main():
    binary, sdk_headers, sdk_libraries = (Path(arg).resolve() for arg in sys.argv[1:])
    repo = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="nvr-recordings-") as directory:
        work = Path(directory)
        stub = work / "sdk_stub.so"
        subprocess.run(["g++", "-std=c++17", "-shared", "-fPIC", f"-I{sdk_headers}",
                        str(repo / "tests/recordings_sdk_stub.cc"), "-o", str(stub)], check=True)
        for codec, encoder, opts in [
            ("h264", "libx264", ["-x264-params", "repeat-headers=1"]),
            ("long", "libx264", ["-x264-params", "repeat-headers=1"]),
            ("hevc", "libx265", ["-x265-params", "repeat-headers=1:pools=none:frame-threads=1:log-level=error"]),
        ]:
            es = work / f"{codec}.es"
            fmt = "h264" if codec == "long" else codec
            subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                            "testsrc2=size=96x64:rate=25", "-frames:v", ("28" if codec == "long" else "3"), "-c:v", encoder,
                            "-threads", "1", "-bf", "0", "-g", "25", *opts,
                            "-f", fmt, str(es)], check=True)
            packets = json.loads(subprocess.check_output(["ffprobe", "-v", "error", "-f", fmt,
                              "-show_entries", "packet=pos,size,flags", "-of", "json", str(es)]))["packets"]
            (work / f"{codec}.index").write_text("".join(
                f"{packet['pos']} {packet['size']} {int('K' in packet['flags'])}\n" for packet in packets
            ))

        subprocess.run(["ffmpeg","-v","error","-f","lavfi","-i","color=c=blue:s=96x64",
                        "-frames:v","1","-threads","1",str(work/"frame.jpg")],check=True)
        existing = work/"plans"
        (existing/"images").mkdir(parents=True)
        (existing/"images"/"1-1.jpg").write_bytes((work/"frame.jpg").read_bytes())
        (existing/"state.json").write_text(json.dumps(dict(
            devices={"6-1":dict(id="6-1",name="停用设备",brand="dahua",host="192.0.2.16",channel=33,
                                port=80,username="fixture",password="fixture-only")},
            plans={"6-2":dict(id="6-2",name="停用计划",mode="live",media_type="snapshot",enabled=True,
                              targets=[dict(device_id="6-1",channels=[33])])},storage={},
            records=[dict(id="1-1",plan="preset",camera="fixture",time="2026-10-01T01:00:00",
                          channel=1,status="success",has_image=True)])))
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]

        runtime_libs = os.environ.get("LD_LIBRARY_PATH", "")
        env = dict(os.environ, NVR_LISTEN_HOST="127.0.0.1", NVR_LISTEN_PORT=str(port),
                   NVR_SDK_LIB_DIR=str(sdk_libraries), NVR_SDK_LOG_DIR=str(work / "sdklog"),
                   NVR_OUTPUT_DIR=str(work / "downloads"), NVR_PLAN_DIR=str(work / "plans"), NVR_WEB_ROOT=str(repo / "web"),
                   NVR_TEST_ES_DIR=str(work), NVR_MAX_CONCURRENCY="1",
                   LD_LIBRARY_PATH=f"{runtime_libs}:{sdk_libraries}" if runtime_libs else str(sdk_libraries),
                   LD_PRELOAD=str(stub))

        def call(path, body=None, method=None, extra_headers=None):
            headers = {"Content-Type": "application/json"} if body is not None else {}
            if extra_headers:
                headers.update(extra_headers)
            request = Request(f"http://127.0.0.1:{port}{path}",
                              data=json.dumps(body).encode() if body is not None else None, headers=headers, method=method)
            try:
                with urlopen(request, timeout=12) as response:
                    return response.status, response.headers, response.read()
            except HTTPError as error:
                with error:
                    return error.code, error.headers, error.read()

        def launch(log):
            return subprocess.Popen([str(binary), "-c", str(work / "absent.json")],
                                    env=env, stdout=log, stderr=subprocess.STDOUT, cwd=repo)

        def wait_ready(process):
            for _ in range(100):
                if process.poll() is not None:
                    raise RuntimeError("service exited")
                try:
                    if call("/nvr/health")[0] == 200:
                        return
                except URLError:
                    pass
                time.sleep(0.05)
            raise RuntimeError("service did not become ready")

        def wait_for(get, predicate, message):
            for _ in range(100):
                value = get()
                if predicate(value):
                    return value
                time.sleep(.05)
            raise AssertionError((message, value))

        def get_task(task_id):
            status, _, data = call("/nvr/download/"+task_id)
            assert status == 200, data
            return json.loads(data)["data"]

        def get_run(run_id):
            status, _, data = call("/manage/runs")
            assert status == 200, data
            return next((row for row in json.loads(data) if row["id"] == run_id), {})

        def submit(body):
            status, _, data = call("/nvr/download", body)
            assert status == 200, data
            return json.loads(data)["data"]["taskId"]

        with (work / "service.log").open("wb") as log:
            process = launch(log)
            try:
                wait_ready(process)
                assert call("/manage/records/1-1/image")[2][:2]==b"\xff\xd8"
                (existing/"state.json").write_text("fixture: do not read again")
                for entry in ("/", "/nvr/"):
                    status, _, result = call(entry)
                    assert status == 200 and b'/manage/' in result and b'id="token-dialog"' not in result, entry
                for prefix in ("", "/nvr"):
                    status,_,body=call(prefix+"/")
                    assert status==200 and b"./assets/downloads.js" in body
                    for old_path in ("/tools", "/tools/", "/dashboard", "/dashboard/", "/dashboard/index.html", "/index.html"):
                        assert call(prefix+old_path)[0]==404,(prefix,old_path)
                    for asset in ("dashboard.js", "dashboard.css", "time-picker.js", "downloads.js"):
                        assert call(prefix+"/assets/"+asset)[0]==200,asset
                    assert call(prefix+"/assets/index.html")[0]==404
                current = dict(ip="192.0.2.10", username="test", password="", channel=33,
                               startTime="2026-10-01T01:00:00", endTime="2026-10-01 01:00:03",
                               timeout_ms=8000)
                for obsolete_path in ("/recordings", "/nvr/recordings"):
                    assert call(obsolete_path, {})[0] == 404
                artifact_ids={}
                for codec, channel in [("h264", 33), ("hevc", 34)]:
                    status, headers, data = call("/nvr/download/sync", dict(current, channel=channel, timeoutSeconds=8))
                    assert status == 200, (status, data[:200])
                    assert headers.get_content_type() == "video/mp4"
                    artifact_ids[codec]=headers["X-Artifact-Id"]
                    assert artifact_ids[codec] and int(headers["Content-Length"])==len(data)
                    assert headers["X-Download-Frames"] == "3"
                    assert headers["X-Download-Resolution"] == "96x64"
                    output = work / f"{codec}.mp4"
                    output.write_bytes(data)
                    metadata = json.loads(subprocess.check_output([
                        "ffprobe", "-v", "error", "-select_streams", "v:0", "-count_frames",
                        "-show_entries", "stream=codec_name,nb_read_frames", "-of", "json", str(output)
                    ]))["streams"][0]
                    assert metadata == {"codec_name": codec, "nb_read_frames": "3"}, metadata
                    subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-i", str(output), "-f", "null", "-"], check=True)

                status, headers, cached = call("/nvr/download/sync", dict(current, timeoutSeconds=8,
                    startTime="20261001010000"))
                assert status==200 and headers["X-Artifact-Id"]==artifact_ids["h264"] and headers["X-Artifact-Reused"]=="true"
                assert cached==(work/"h264.mp4").read_bytes()
                status, _, data=call("/nvr/download",current)
                async_reuse=json.loads(data)["data"]
                assert status==200 and async_reuse["reused"] and async_reuse["artifactId"]==artifact_ids["h264"]
                status, headers, _=call("/nvr/download/sync",dict(current,password="different",timeoutSeconds=8))
                assert status==200 and headers["X-Artifact-Id"]!=artifact_ids["h264"] and not headers["X-Artifact-Reused"]
                alternate_id=headers["X-Artifact-Id"]
                status, _, payload=call("/nvr/artifacts?limit=1&offset=1")
                assert status==200 and len(json.loads(payload)["data"])==1
                assert call("/nvr/artifacts?limit=0")[0]==400
                retired=artifact_ids["hevc"]
                artifact_path="/nvr/artifacts/"+retired
                status, _, payload=call(artifact_path)
                detail=json.loads(payload)["data"]
                assert status==200 and detail["expiresAt"] and detail["artifactId"]==retired
                assert (datetime.fromisoformat(detail["expiresAt"])-datetime.fromisoformat(detail["finishedAt"])).total_seconds()==7*86400
                assert call(artifact_path+"/file")[2]==(work/"hevc.mp4").read_bytes()
                assert call(artifact_path,method="DELETE",extra_headers={"Sec-Fetch-Site":"cross-site"})[0]==403
                assert call(artifact_path,method="DELETE")[0]==204
                assert call(artifact_path,method="DELETE")[0]==204
                assert not (work/"downloads"/detail["fileName"]).exists()
                assert call(artifact_path+"/file")[0]==404
                assert call("/nvr/download/"+retired+"/file")[0]==410
                assert get_task(retired)["status"]=="COMPLETED" and not get_task(retired)["artifactAvailable"]
                status, headers, _=call("/nvr/download/sync",dict(current,channel=34,timeoutSeconds=8))
                assert status==200 and headers["X-Artifact-Id"]!=retired and not headers["X-Artifact-Reused"]

                status, _, data = call("/nvr/download/sync", dict(current, channel=35, timeoutSeconds=8))
                failure = json.loads(data)["data"]
                assert status == 500 and failure["status"] == "FAILED", data
                assert failure["mediaErrorCode"] == "unsupported_stream" and failure["mediaErrorStatus"] == 501, data

                status, _, data = call("/nvr/download", dict(current, stream_type=1))
                assert status == 200 and not json.loads(data)["data"].get("reused"), data
                task_id = json.loads(data)["data"]["taskId"]
                for _ in range(80):
                    status, _, data = call(f"/nvr/download/{task_id}")
                    assert status == 200, data
                    task = json.loads(data)["data"]
                    if task["status"] == "COMPLETED":
                        break
                    assert task["status"] in ("QUEUED", "RUNNING"), task
                    time.sleep(0.1)
                else:
                    raise RuntimeError("asynchronous task failed to finish")
                status, headers, data = call(task["fileUrl"])
                assert status == 200 and headers.get_content_type() == "video/mp4" and b"ftyp" in data[:32]
                status, headers, data = call("/nvr/download/sync", dict(current, timeoutSeconds=8))
                assert status == 200 and headers.get_content_type() == "video/mp4" and b"ftyp" in data[:32]
                assert call("/manage/devices")[0] == 200
                assert call("/nvr/manage/devices")[0] == 200
                assert call("/manage/devices", extra_headers={"Sec-Fetch-Site": "cross-site"})[0] == 403
                assert call("/manage/devices", {}, extra_headers={"Sec-Fetch-Site": "cross-site"})[0] == 403
                assert call("/manage/devices", {}, extra_headers={"Sec-Fetch-Site": "same-site"})[0] == 403
                connection=dict(host="192.0.2.10",username="test",password="test")
                for brand in ("dahua","uniview"):
                    for route in ("/manage/devices","/manage/discover","/manage/inspect","/manage/capture"):
                        status,_,payload=call(route,dict(connection,brand=brand))
                        assert status==400 and json.loads(payload)["error"]["code"]=="unsupported_brand",payload
                paused=next(p for p in json.loads(call("/manage/plans")[2]) if p["id"]=="6-2")
                assert paused["supported"] is False
                assert call("/manage/plans/6-2/run",{})[0]==400
                assert call("/manage/devices/6-1/channels")[0]==400
                assert call("/manage/capture",dict(device_id="6-1"))[0]==400
                status,_,payload=call("/manage/inspect",connection)
                details=json.loads(payload)
                assert status==200 and details["name"]=="测试录像机" and details["device_type"]=="nvr",payload
                assert details["model"]=="DS-TEST" and "default_channel" not in details
                assert details["channels"][0]["name"]=="东门入口" and details["channels"][0]["status"]=="online"
                assert details["channels"][1]["status"]=="connecting" and details["channels"][2]["status"]=="unconfigured"

                status,_,payload=call("/manage/devices",connection)
                device=json.loads(payload)
                assert status==200 and "password" not in device and device["name"]=="测试录像机" and "channel" not in device,payload
                assert device["channels"]==details["channels"]
                key=device["id"]
                status,_,payload=call(f"/nvr/manage/devices/{key}/channels")
                assert status==200 and json.loads(payload)==details["channels"],payload
                assert json.loads(call(f"/manage/devices/{key}/info")[2])==details
                assert all("channel" not in d for d in json.loads(call("/manage/devices")[2]))
                assert any(d["id"]=="6-1" and not d["supported"] for d in json.loads(call("/manage/devices")[2]))
                channel_route=f"/nvr/manage/devices/{key}/channels/34"
                request_range=dict(startTime=current["startTime"],endTime=current["endTime"])
                for action in ("records/search","download"):
                    status,_,payload=call(f"/nvr/manage/devices/{key}/{action}",request_range)
                    assert status==400 and json.loads(payload)["error"]["code"]=="channel_required",payload
                status,_,payload=call(channel_route+"/records/search",request_range)
                assert status==200 and len(json.loads(payload)["data"]["files"])==1,payload
                assert not json.loads(payload)["data"]["files"][0].get("localArtifacts"), "Must not attach copies from other credentials."
                status,_,payload=call(channel_route+"/records/search",dict(request_range,channel=33))
                assert status==400 and json.loads(payload)["error"]["code"]=="channel_mismatch",payload
                assert call(f"/nvr/manage/devices/{key}/channels/1025/download",request_range)[0]==400
                status,_,payload=call(channel_route+"/download",request_range)
                assert status==200 and json.loads(payload)["data"]["channel"]==34,payload
                local_task=json.loads(payload)["data"]["taskId"]
                completed=wait_for(lambda:get_task(local_task),lambda t:t["status"]=="COMPLETED","local copy not saved")
                clip_file=work/"downloads"/completed["fileName"]
                def linked():
                    return json.loads(call(channel_route+"/records/search",request_range)[2])["data"]["files"][0].get("localArtifacts",[])
                assert [copy["id"] for copy in linked()]==[completed["artifactId"]]
                # An absent file is not offered for deletion even before SQLite cleanup.
                hidden=clip_file.with_suffix(".fixture")
                clip_file.rename(hidden)
                assert not linked()
                hidden.rename(clip_file)
                assert linked()
                assert call("/manage/capture",{"device_id":key})[0]==400
                status,_,payload=call("/manage/capture",{"device_id":key,"channel":33})
                assert status==200 and payload[:2]==b"\xff\xd8",status
                status,_,payload=call("/manage/storage",{"secret_access_key":"synthetic-secret"},method="PUT")
                assert status==200 and json.loads(payload)["has_secret"] and "synthetic-secret" not in payload.decode()
                planbase={"name":"fixture", "targets":[{"device_id":key,"channels":[36]}], "enabled":False}
                def run_plan(config):
                    status,_,payload=call("/manage/plans",dict(planbase,**config))
                    assert status==200,payload
                    plan=json.loads(payload)
                    status,_,payload=call("/manage/plans/"+plan["id"]+"/run",{})
                    assert status==202,payload
                    run=json.loads(payload)["run_id"]
                    summary = wait_for(lambda: get_run(run),
                                       lambda row: row.get("status") in ("success", "failed", "partial"),
                                       "plan did not finish")
                    assert summary["status"] == "success" and summary["success"] == 1 and summary["failed"] == 0, summary
                    return next(row for row in json.loads(call("/manage/records")[2]) if row.get("run_id") == run)
                photo=run_plan(dict(mode="history",history_kind="times",history_times=["2026-10-01T01:00:01"]))
                assert photo["has_image"] and photo["status"]=="success",photo
                assert call("/manage/records/1-1/image")[2][:2]==b"\xff\xd8"
                assert call("/manage/records/"+photo["id"]+"/image")[2][:2]==b"\xff\xd8"
                assert call("/manage/plans",dict(planbase,mode="live",media_type="video",interval_seconds=10,duration_seconds=15))[0]==400
                for mode in ("live","history"):
                    cfg=dict(mode=mode,media_type="video",duration_seconds=1,interval_seconds=10)
                    if mode=="history":cfg.update(history_start="2026-10-01T01:00:00",history_end="2026-10-01T01:00:03",history_interval_seconds=10)
                    row=run_plan(cfg)
                    assert row["has_video"] and row["status"]=="success",row
                    status,headers,mp4=call("/manage/records/"+row["id"]+"/video")
                    assert status==200 and headers.get_content_type()=="video/mp4",status
                    clip=work/(mode+"-plan.mp4");clip.write_bytes(mp4)
                    subprocess.run(["ffmpeg","-v","error","-xerror","-i",str(clip),"-f","null","-"],check=True)
                status,_,payload=call("/manage/plans",dict(planbase,mode="live",interval_seconds=60,
                    targets=[{"device_id":key,"channels":"all"}]))
                assert status==200,payload
                all_plan=json.loads(payload)["id"]
                status,_,payload=call(f"/manage/plans/{all_plan}/run",{})
                assert status==202,payload
                all_run=json.loads(payload)["run_id"]
                summary=wait_for(lambda:get_run(all_run),lambda row:row.get("status") in ("success","failed","partial"),"all-channel plan did not finish")
                assert summary["success"]==3 and summary["failed"]==0,summary
                assert {row["channel"] for row in json.loads(call("/manage/records")[2]) if row.get("run_id")==all_run}=={33,34,36}
                if browser_binary:=os.environ.get("NVR_TEST_BROWSER"):
                    from playwright.sync_api import sync_playwright
                    with sync_playwright() as playwright:
                        browser=playwright.chromium.launch(executable_path=browser_binary, headless=True, args=["--no-sandbox"])
                        page=browser.new_page(viewport={"width":414,"height":850})
                        picker=page.locator("#time-wheel-dialog")
                        def set_time(trigger, day, hour, minute, second):
                            page.locator(trigger).locator("..").locator(".time-wheel-trigger").click()
                            picker.locator("#time-wheel-date").fill(day)
                            for key,value in (("小时",hour),("分钟",minute),("秒",second)):
                                wheel=picker.get_by_role("listbox",name=key,exact=True)
                                wheel.get_by_role("option",name=f"{value:02}",exact=True).click()
                                assert wheel.get_by_role("option",name=f"{value:02}",exact=True).get_attribute("aria-selected")=="true"
                            picker.get_by_role("button",name="确定",exact=True).click()
                            picker.wait_for(state="hidden")
                        page.goto(f"http://127.0.0.1:{port}/nvr/")
                        page.get_by_text("服务在线").wait_for()
                        page.get_by_role("button",name="设备",exact=True).click()
                        assert page.get_by_role("columnheader",name="默认通道").count()==0
                        assert page.locator('#devices [data-action="capture"]').count()==0
                        page.get_by_role("button",name="新增设备",exact=True).click()
                        form=page.locator("#device-form")
                        assert form.locator('input[name="name"], input[name="channel"], select[name="brand"]').count()==0
                        form.locator('input[name="host"]').fill("192.0.2.10")
                        form.locator('input[name="username"]').fill("test")
                        form.locator('input[name="password"]').fill("test")
                        form.get_by_role("button",name="读取设备").click()
                        form.get_by_text("测试录像机 · NVR · DS-TEST · 4 个通道").wait_for()
                        fold=form.locator("#device-inspection")
                        assert fold.evaluate("(el) => !el.open")
                        assert not form.get_by_text("东门入口").is_visible()
                        fold.locator("summary").click()
                        form.get_by_text("东门入口").wait_for()
                        fold.locator("summary").click()
                        assert not form.get_by_text("东门入口").is_visible()
                        page.locator("#device-dialog").get_by_role("button",name="关闭",exact=True).click()
                        page.get_by_role("button",name="设备详情").click()
                        page.get_by_text("共 4 个通道").wait_for()
                        detail_dialog=page.locator("#detail-dialog")
                        assert detail_dialog.get_by_role("columnheader",name="操作").count()==0
                        assert detail_dialog.locator('#detail-channels button').count()==0
                        assert detail_dialog.get_by_text("东门入口").is_visible()
                        detail_dialog.get_by_role("button",name="关闭",exact=True).click()
                        page.get_by_role("button",name="录像与截图",exact=True).click()
                        assert page.locator("#recording-device").input_value()==""
                        page.locator("#recording-device").select_option(key)
                        page.get_by_text("共 3 个已配置通道").wait_for()
                        channels_panel=page.locator('[data-panel="recordings"]')
                        snapshot_row=channels_panel.get_by_role("row").filter(has=page.get_by_role("cell",name="36",exact=True))
                        snapshot_row.get_by_role("button",name="单次截图",exact=True).click()
                        snapshot=page.locator("#snapshot-dialog")
                        assert "通道 36" in snapshot.locator("#snapshot-channel").inner_text()
                        assert snapshot.locator("input").count()==1
                        screenshot=lambda req:req.method=="POST" and req.url.endswith("/manage/capture")
                        snapshot.get_by_role("button",name="回放截图").click()
                        snapshot.get_by_text("请选择有效的回放时间").wait_for()
                        with page.expect_request(screenshot) as live:
                            snapshot.get_by_role("button",name="实时截图").click()
                        assert live.value.post_data_json=={"device_id":key,"channel":36}
                        snapshot.get_by_text("实时截图已生成").wait_for()
                        snapshot.get_by_role("link",name="下载 JPEG").wait_for()
                        set_time("#snapshot-time","2026-10-01",1,0,1)
                        with page.expect_request(screenshot) as replay:
                            snapshot.get_by_role("button",name="回放截图").click()
                        assert replay.value.post_data_json=={"device_id":key,"channel":36,"time":"2026-10-01T01:00:01"}
                        snapshot.get_by_text("实际取帧时间：",exact=False).wait_for()
                        page.wait_for_function("document.getElementById('snapshot-image').naturalWidth > 0")
                        with page.expect_download() as jpeg:
                            snapshot.get_by_role("link",name="下载 JPEG").click()
                        assert jpeg.value.suggested_filename=="channel-36-playback.jpg"
                        assert Path(jpeg.value.path()).read_bytes()[:2]==b"\xff\xd8"
                        snapshot.get_by_role("button",name="返回通道列表").click()
                        channel34=channels_panel.get_by_role("row").filter(has=page.get_by_role("cell",name="34",exact=True))
                        channel34.get_by_role("button",name="录像查询与下载",exact=True).click()
                        recording=page.locator("#recording-dialog")
                        assert "通道 34" in recording.locator("#recording-channel").inner_text()
                        assert recording.locator('input[type="password"], input[name="channel"]').count()==0
                        set_time("#recording-start","2026-10-01",1,0,0)
                        set_time("#recording-end","2026-10-01",1,0,3)
                        assert recording.get_by_role("button",name="开始时间：2026-10-01 01:00:00",exact=True).count()==1
                        with page.expect_request(lambda r: r.method=="POST" and r.url.endswith(channel_route+"/records/search")) as search:
                            recording.get_by_role("button",name="查询录像",exact=True).click()
                        assert search.value.post_data_json=={"startTime":"2026-10-01T01:00:00","endTime":"2026-10-01T01:00:03"}
                        recording.get_by_text("共 1 段录像").wait_for()
                        size=recording.get_by_role("cell",name="2.05 KB",exact=True)
                        assert size.get_attribute("title")=="2048 B"
                        recording.get_by_role("button",name="删除本地副本",exact=True).wait_for()
                        with page.expect_request(lambda r: r.method=="POST" and r.url.endswith(channel_route+"/download")) as download:
                            recording.get_by_role("button",name="下载这段",exact=True).click()
                        assert set(download.value.post_data_json)=={"startTime","endTime"}
                        recording.get_by_role("link",name="保存 MP4",exact=True).wait_for()
                        page.once("dialog",lambda dialog:dialog.accept())
                        with page.expect_request(lambda r:r.method=="DELETE" and r.url.endswith("/nvr/artifacts/"+completed["artifactId"])):
                            recording.get_by_role("button",name="删除本地副本",exact=True).click()
                        recording.get_by_role("button",name="删除本地副本",exact=True).wait_for(state="detached")
                        recording.get_by_role("button",name="查询录像",exact=True).click()
                        recording.get_by_text("共 1 段录像").wait_for()
                        assert not linked() and not clip_file.exists()
                        assert recording.get_by_role("button",name="下载这段",exact=True).count()==1
                        recording.get_by_role("button",name="返回通道列表").click()
                        assert channels_panel.is_visible()
                        channel33=channels_panel.get_by_role("row").filter(has=page.get_by_role("cell",name="33",exact=True))
                        channel33.get_by_role("button",name="录像查询与下载",exact=True).click()
                        assert "通道 33" in recording.locator("#recording-channel").inner_text()
                        assert recording.locator("#recording-start").input_value()==""
                        assert recording.get_by_role("button",name="开始时间：请选择").is_visible()
                        assert recording.get_by_role("button",name="下载这段",exact=True).count()==0
                        recording.get_by_role("button",name="返回通道列表").click()
                        page.get_by_role("button",name="截图计划",exact=True).click()
                        page.get_by_role("button",name="新建计划",exact=True).click()
                        selector=page.locator('#target-editor select')
                        assert selector.input_value()==""
                        selector.select_option(key)
                        fold=page.locator('#target-editor details')
                        fold.get_by_text("通道列表 · 已选 0 / 3").wait_for()
                        assert fold.evaluate("(el) => !el.open")
                        assert not page.locator('#target-editor [data-channel="33"]').is_visible()
                        assert page.locator('#target-editor [data-channel="35"]').count()==0
                        assert page.locator('#target-editor [data-channel]:checked').count()==0
                        all_channels=page.get_by_label("全选已配置通道")
                        all_channels.check()
                        assert page.locator('#target-editor [data-channel]:checked').count()==3
                        fold.get_by_text("通道列表 · 已选 3 / 3").wait_for()
                        assert fold.evaluate("(el) => !el.open")
                        form=page.locator("#plan-form")
                        form.locator('[name="name"]').fill("全选通道回归")
                        form.locator('[name="enabled"]').uncheck()
                        with page.expect_request(lambda req:req.method=="POST" and req.url.endswith("/manage/plans")) as saved:
                            form.get_by_role("button",name="保存计划").click()
                        assert saved.value.post_data_json["targets"]==[{"device_id":key,"channels":"all"}]
                        page.locator("#plan-dialog").wait_for(state="hidden")
                        page.get_by_role("button",name="视频保存计划",exact=True).click()
                        page.get_by_role("button",name="新建视频计划").click()
                        page.get_by_text("单段保存时长",exact=False).wait_for()
                        page.locator('#target-editor select').select_option(key)
                        fold=page.locator('#target-editor details')
                        fold.locator("summary").click()
                        chosen=page.locator('#target-editor [data-channel="33"]')
                        chosen.wait_for()
                        assert page.locator("#target-editor [data-channel]:checked").count()==0
                        chosen.check()
                        assert chosen.is_checked()
                        fold.locator("summary").click()
                        assert fold.evaluate("(el) => !el.open") and chosen.is_checked()
                        page.locator("#plan-dialog").get_by_role("button",name="关闭").click()
                        page.get_by_role("button",name="执行记录",exact=True).click()
                        assert page.locator("#runs tr").count() >= 3
                        assert page.evaluate("document.documentElement.scrollWidth")<=414
                        original_url=page.url
                        navigation_token=page.evaluate("window.__testSamePage = Math.random()")
                        page.get_by_role("button",name="下载任务与文件",exact=True).click()
                        assert page.url==original_url+"#downloads"
                        assert page.evaluate("window.__testSamePage")==navigation_token
                        panel=page.locator('[data-panel="downloads"]')
                        assert panel.get_by_role("heading",name="服务器录像文件清理").is_visible()
                        assert panel.locator('input, [data-action="recording-search"]').count()==0
                        page.get_by_role("button",name="录像与截图",exact=True).click()
                        channel33.get_by_role("button",name="录像查询与下载",exact=True).click()
                        recording.get_by_role("button",name="下载任务与文件",exact=True).click()
                        assert not recording.is_visible() and panel.is_visible()
                        assert page.evaluate("window.__testSamePage")==navigation_token
                        page.goto(f"http://127.0.0.1:{port}/nvr/#downloads")
                        assert page.url==original_url+"#downloads"
                        assert panel.is_visible()
                        assert page.get_by_role("button",name="刷新任务").is_visible()
                        page.locator("#artifactList").get_by_role("button",name="删除服务器文件").first.wait_for()
                        # Delete the first listed item only if it is not a fixture needed later.
                        disposable = call("/nvr/download/sync",dict(current,password="browser-delete",timeoutSeconds=8))[1]["X-Artifact-Id"]
                        assert disposable != alternate_id
                        page.get_by_role("button",name="刷新文件").click()
                        page.locator('#artifactList button[data-file-id="'+disposable+'"]').wait_for()
                        page.once("dialog", lambda dialog: dialog.accept())
                        page.locator('#artifactList button[data-file-id="'+disposable+'"]').click()
                        wait_for(lambda: call("/nvr/artifacts/"+disposable)[0],lambda status: status==404,"web delete not persisted")
                        browser.close()
                        print("PASS: read-only details, channel-scoped live/replay screenshots and recording, and in-dashboard downloads")
                # Kill the real service process while a download and a two-shot plan are in flight.
                # The stub pauses only on channel 37. No device or cloud is contacted.
                stall = dict(current, channel=37, password="do-not-persist-this")
                running = submit(stall)
                wait_for(lambda: get_task(running), lambda t: t["status"] == "RUNNING", "download not running")
                status, headers, pending=call("/nvr/download/sync",dict(stall,timeoutSeconds=1))
                assert status==202 and not headers["X-Artifact-Id"] and json.loads(pending)["data"]["taskId"]==running
                queued = submit(dict(current, channel=33, startTime="2026-10-01 01:00:01"))
                canceled = submit(dict(current, channel=34, startTime="2026-10-01 01:00:01"))
                assert get_task(queued)["status"] == "QUEUED"
                assert call("/nvr/download/"+canceled, method="DELETE")[0] == 200
                assert get_task(canceled)["status"] == "CANCELED"
                status, _, result = call("/manage/plans", dict(planbase,mode="live",interval_seconds=10,
                                             targets=[{"device_id":key,"channels":[36,37]}]))
                assert status == 200, result
                interrupted_plan = json.loads(result)["id"]
                status, _, result = call("/manage/plans/"+interrupted_plan+"/run", {})
                assert status == 202, result
                unfinished_run = json.loads(result)["run_id"]
                wait_for(lambda: get_run(unfinished_run),
                         lambda row: row.get("status") == "running" and row.get("success") == 1,
                         "no committed partial plan progress")
                process.kill()
                process.wait(timeout=10)
                process = launch(log)
                wait_ready(process)
                assert get_task(running)["status"] == get_task(queued)["status"] == "INTERRUPTED"
                assert get_task(canceled)["status"] == "CANCELED"
                assert get_task(task_id)["status"] == "COMPLETED"
                status, headers, data=call("/nvr/download/sync",dict(current,timeoutSeconds=8))
                assert status==200 and headers["X-Artifact-Id"]==artifact_ids["h264"] and headers["X-Artifact-Reused"]=="true"
                assert data==(work/"h264.mp4").read_bytes()
                assert call("/nvr/artifacts/"+retired+"/file")[0]==404 and not (work/"downloads"/detail["fileName"]).exists()
                assert b"ftyp" in call(get_task(task_id)["fileUrl"])[2][:32]
                assert any(t["taskId"]==task_id for t in json.loads(call("/nvr/download")[2])["data"])
                resumed = get_run(unfinished_run)
                assert resumed["status"] == "interrupted" and resumed["success"] == 1, resumed
                rows = [r for r in json.loads(call("/manage/records")[2]) if r.get("run_id")==unfinished_run]
                assert len(rows)==1 and call("/manage/records/"+rows[0]["id"]+"/image")[2][:2]==b"\xff\xd8"
                assert call("/manage/records/1-1/image")[2][:2]==b"\xff\xd8"
                assert call("/manage/records/"+photo["id"]+"/image")[2][:2]==b"\xff\xd8"
                assert any(p["id"]==interrupted_plan and p["status"]=="interrupted" for p in json.loads(call("/manage/plans")[2]))
                path = work/"plans"/"tasks.sqlite3"
                assert path.stat().st_mode & 0o777 == 0o600
                db = sqlite3.connect(f"file:{path}?mode=ro",uri=True)
                try:
                    assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
                    assert db.execute("SELECT id FROM download_artifacts WHERE id=?",(artifact_ids["h264"],)).fetchone()
                    assert not db.execute("SELECT id FROM download_artifacts WHERE id=?",(retired,)).fetchone()
                    assert not db.execute("SELECT id FROM download_artifacts WHERE payload LIKE '%different%'").fetchone()
                    assert not db.execute("SELECT 1 FROM job_state WHERE kind='download' AND payload LIKE '%do-not-persist-this%'").fetchone()
                finally:
                    db.close()
                print("PASS: sync/async cache sharing, credential isolation, file deletion and persistent reuse")
                print("PASS: SIGKILL recovery preserves finished artifacts and partial plan results; unfinished work stays interrupted")
                print("PASS: dashboard without login, saved devices/channels, screenshots, OSS secret redaction, live/history MP4 plans")
                print("PASS: H.264/H.265 sync download + decode, B-frame error, async download, removed route checks")
            except Exception:
                print((work / "service.log").read_text(errors="replace"), file=sys.stderr)
                raise
            finally:
                if process.poll() is None:
                    process.terminate()
                    process.wait(timeout=10)


if __name__ == "__main__":
    main()
