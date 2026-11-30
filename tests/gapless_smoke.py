#!/usr/bin/env python3
"""Exercise native two-track playback with a clocked, disposable sink."""
import functools
import http.server
import tempfile
import threading
import time
import wave
from pathlib import Path
from upnp_smoke import Renderer, check
from http_pcm_smoke import set_uri, play, wait_state, AVT, INSTANCE
import sys

def run(renderer):
    with tempfile.TemporaryDirectory() as directory:
        for name in ("first.wav", "second.wav", "replacement.wav"):
            with wave.open(str(Path(directory) / name), "wb") as wav:
                wav.setnchannels(2); wav.setsampwidth(2); wav.setframerate(44100)
                wav.writeframes(bytes(44100 * 4 * 3))
        next_requested = threading.Event()
        allow_second_response = threading.Event()
        allow_second_response.set()

        class Handler(http.server.SimpleHTTPRequestHandler):
            def do_GET(self):
                if self.path == "/second.wav" and not allow_second_response.is_set():
                    next_requested.set()
                    if not allow_second_response.wait(timeout=15):
                        return
                try:
                    super().do_GET()
                except (BrokenPipeError, ConnectionResetError):
                    # Stopping playback can cancel the prefetch connection.
                    pass

        handler = functools.partial(Handler, directory=directory)
        with http.server.ThreadingHTTPServer(("127.0.0.1",0),handler) as server:
            thread = threading.Thread(target=server.serve_forever,daemon=True)
            thread.start()
            base = f"http://127.0.0.1:{server.server_port}"
            first, second = base + "/first.wav", base + "/second.wav"
            def queue(uri):
                renderer.call(AVT, "SetNextAVTransportURI",
                              {**INSTANCE, "NextURI": uri, "NextURIMetaData": ""})

            def begin_prefetch():
                next_requested.clear()
                allow_second_response.clear()
                set_uri(renderer, first)
                queue(second)
                play(renderer)
                assert next_requested.wait(timeout=10), "Second track was not prefetched"
                media = renderer.call(AVT, "GetMediaInfo", INSTANCE)
                check(media["CurrentURI"], first, "Current track during prefetch")

            try:
                begin_prefetch()
                renderer.call(AVT, "Stop", INSTANCE)
                check(renderer.call(AVT, "GetMediaInfo", INSTANCE)["NextURI"],
                      second, "Next track retained after Stop")
                allow_second_response.set()

                play(renderer)
                seen = []
                durations = {first: set(), second: set()}
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline:
                    transport = renderer.call(AVT,"GetTransportInfo",INSTANCE)
                    media = renderer.call(AVT,"GetMediaInfo",INSTANCE)
                    uri = media["CurrentURI"]
                    if not seen or seen[-1] != uri:
                        seen.append(uri)
                    position = renderer.call(AVT, "GetPositionInfo", INSTANCE)
                    if position["TrackURI"] in durations:
                        durations[position["TrackURI"]].add(position["TrackDuration"])
                    if transport["CurrentTransportStatus"] != "OK":
                        raise AssertionError(transport)
                    if transport["CurrentTransportState"] == "STOPPED":
                        break
                    time.sleep(.05)
                assert first in seen and second in seen, seen
                assert seen.index(first) < seen.index(second), seen
                for uri, values in durations.items():
                    assert "0:00:03" in values, (uri, values)
                wait_state(renderer,"STOPPED","OK")
                print("PASS: queued track survives Stop during prefetch and both durations are published")

                for replacement in ("", base + "/replacement.wav"):
                    begin_prefetch()
                    queue(replacement)
                    check(renderer.call(AVT, "GetMediaInfo", INSTANCE)["NextURI"],
                          replacement, "Updated queue during prefetch")
                    allow_second_response.set()
                    deadline = time.monotonic() + 15
                    while time.monotonic() < deadline:
                        state = renderer.call(AVT, "GetTransportInfo", INSTANCE)
                        media = renderer.call(AVT, "GetMediaInfo", INSTANCE)
                        assert media["CurrentURI"] != second, media
                        check(state["CurrentTransportStatus"], "OK", "Queue edit status")
                        if state["CurrentTransportState"] == "STOPPED":
                            break
                        time.sleep(.05)
                    else:
                        raise AssertionError("Renderer did not stop after the queue edit")
                    check(media["CurrentURI"], replacement or first, "Final track after queue edit")
                    check(media["NextURI"], "", "Queue after playback")
                print("PASS: clearing or replacing a prefetch skips the withdrawn track")
            finally:
                allow_second_response.set()
                renderer.call(AVT,"Stop",INSTANCE)
                set_uri(renderer,"")
                server.shutdown()
                thread.join(timeout=5)

if __name__ == "__main__":
    assert len(sys.argv) == 3 and sys.argv[2] == "--test-instance"
    run(Renderer(sys.argv[1]))
