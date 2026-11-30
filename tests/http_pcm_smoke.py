#!/usr/bin/env python3
"""HTTP/PCM smoke test. Only use a disposable renderer with a fake audio sink."""
import argparse
import functools
import http.server
import socket
import tempfile
import threading
import time
import wave
from pathlib import Path
from upnp_smoke import Renderer, check

AVT = "AVTransport"
INSTANCE = {"InstanceID": "0"}


def wait_state(renderer, state, status, seconds=15):
    deadline = time.monotonic() + seconds
    last = None
    while time.monotonic() < deadline:
        last = renderer.call(AVT, "GetTransportInfo", INSTANCE)
        if last["CurrentTransportState"] == state and last["CurrentTransportStatus"] == status:
            return
        time.sleep(0.1)
    raise AssertionError(f"Expected {state}/{status}, last transport response: {last}")


def set_uri(renderer, uri):
    renderer.call(AVT, "SetAVTransportURI",
                  {**INSTANCE, "CurrentURI": uri, "CurrentURIMetaData": ""})


def play(renderer):
    renderer.call(AVT, "Play", {**INSTANCE, "Speed": "1"})


def run(renderer):
    with tempfile.TemporaryDirectory() as directory:
        # Silent stereo PCM, 16-bit, 44.1 kHz. The runner has no real DAC.
        with wave.open(str(Path(directory) / "test.wav"), "wb") as wav:
            wav.setnchannels(2)
            wav.setsampwidth(2)
            wav.setframerate(44100)
            wav.writeframes(bytes(44100 * 4 * 3))
        with wave.open(str(Path(directory) / "long.wav"), "wb") as wav:
            wav.setparams((2, 2, 44100, 0, "NONE", "not compressed"))
            wav.writeframes(bytes(44100 * 4 * 8))
        payload = (Path(directory) / "long.wav").read_bytes()
        byte_ranges = {"/interrupted.wav": [], "/seek.wav": []}
        interrupted = False

        class Handler(http.server.SimpleHTTPRequestHandler):
            def do_GET(self):
                nonlocal interrupted
                if self.path not in byte_ranges:
                    try:
                        super().do_GET()
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                    return
                range_header = self.headers.get("Range")
                start = 0
                if range_header:
                    start = int(range_header.removeprefix("bytes=").split("-", 1)[0])
                    byte_ranges[self.path].append(start)
                    self.send_response(206)
                    self.send_header("Content-Range", f"bytes {start}-{len(payload)-1}/{len(payload)}")
                else:
                    self.send_response(200)
                self.send_header("Content-Type", "audio/wav")
                self.send_header("Content-Length", str(len(payload) - start))
                self.send_header("Accept-Ranges", "bytes")
                self.end_headers()
                try:
                    if self.path == "/interrupted.wav" and not interrupted and start == 0:
                        interrupted = True
                        self.wfile.write(payload[:65536])
                        self.wfile.flush()
                        self.connection.shutdown(socket.SHUT_WR)
                        self.close_connection = True
                    else:
                        self.wfile.write(payload[start:])
                except (BrokenPipeError, ConnectionResetError):
                    pass

        handler = functools.partial(Handler, directory=directory)
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            base = f"http://127.0.0.1:{server.server_port}"
            try:
                set_uri(renderer, base + "/missing.wav")
                play(renderer)
                wait_state(renderer, "STOPPED", "ERROR_OCCURRED")
                check(renderer.call(AVT, "GetMediaInfo", INSTANCE)["CurrentURI"],
                      base + "/missing.wav", "Failed URI retained")
                set_uri(renderer, base + "/test.wav")
                check(renderer.call(AVT, "GetTransportInfo", INSTANCE)["CurrentTransportStatus"],
                      "OK", "New URI resets error status")
                play(renderer)
                renderer.call(AVT, "SetAVTransportURI",
                              {**INSTANCE, "CurrentURI": "unsupported-test-scheme://track",
                               "CurrentURIMetaData": ""}, fault=703)
                wait_state(renderer, "STOPPED", "ERROR_OCCURRED")
                set_uri(renderer, base + "/test.wav")
                play(renderer)
                wait_state(renderer, "STOPPED", "OK", seconds=15)
                print("PASS: HTTP error reported, subsequent PCM stream completed normally")

                set_uri(renderer, base + "/interrupted.wav")
                play(renderer)
                wait_state(renderer, "STOPPED", "OK")
                assert interrupted and any(offset > 0 for offset in byte_ranges["/interrupted.wav"])
                print("PASS: renderer completes WAV playback after resuming an interrupted HTTP response")

                set_uri(renderer, base + "/seek.wav")
                play(renderer)
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    position = renderer.call(AVT, "GetPositionInfo", INSTANCE)
                    if position["TrackDuration"] == "0:00:08":
                        break
                    time.sleep(.05)
                else:
                    raise AssertionError("WAV duration unavailable before seek")
                renderer.call(AVT, "Seek", {**INSTANCE, "Unit": "REL_TIME", "Target": "0:00:05"})
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    position = renderer.call(AVT, "GetPositionInfo", INSTANCE)
                    if position["RelTime"] in {"0:00:06", "0:00:07", "0:00:08"}:
                        break
                    time.sleep(.05)
                else:
                    raise AssertionError(f"Playback did not advance from the seek target: {position}")
                assert any(offset > 0 for offset in byte_ranges["/seek.wav"])
                wait_state(renderer, "STOPPED", "OK")
                print("PASS: WAV seek uses a byte range and playback advances from the target")
            finally:
                renderer.call(AVT, "Stop", INSTANCE)
                set_uri(renderer, "")
                server.shutdown()
                thread.join(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base_url")
    parser.add_argument("--test-instance", action="store_true")
    args = parser.parse_args()
    if not args.test_instance:
        parser.error("--test-instance is required")
    run(Renderer(args.base_url))
