"""Run the SDK tests with isolated profiles and a loopback container credential endpoint."""

import datetime
import json
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer


class CredentialsHandler(BaseHTTPRequestHandler):
    requests = 0

    def do_GET(self):
        CredentialsHandler.requests += 1
        attempt = CredentialsHandler.requests
        # An expired response, then one inside the SDK's five-second refresh window,
        # then a cacheable response. No sleeps or wall-clock expiry races are needed.
        lifetime = {1: -60, 2: 4}.get(attempt, 3600)
        expiration = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=lifetime)
        response = json.dumps({
            "AccessKeyId": f"id-{attempt}",
            "SecretAccessKey": f"secret-{attempt}",
            "Token": f"token-{attempt}",
            "Expiration": expiration.strftime("%Y-%m-%dT%H:%M:%SZ"),
        }).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)


def run_test(name, env):
    subprocess.run([sys.argv[1], f"--gtest_filter=CredentialsTest.{name}"], env=env, check=True)


def main():
    with tempfile.TemporaryDirectory() as home:
        env = {
            "CLP_TEST_ISOLATED_AWS": "1",
            "HOME": home,
            "AWS_EC2_METADATA_DISABLED": "true",
            "AWS_REGION": "us-east-1",
        }
        run_test("missingCredentials", env)
        run_test("overlappingCatalogs", {
            **env,
            "AWS_ACCESS_KEY_ID": "example-id",
            "AWS_SECRET_ACCESS_KEY": "example-secret",
        })
        with HTTPServer(("127.0.0.1", 0), CredentialsHandler) as server:
            env["AWS_CONTAINER_CREDENTIALS_FULL_URI"] = (
                f"http://127.0.0.1:{server.server_port}/credentials"
            )
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                run_test("refresh", env)
            finally:
                server.shutdown()
        if CredentialsHandler.requests != 3:
            raise RuntimeError(f"Expected three credential fetches, got {CredentialsHandler.requests}")


if __name__ == "__main__":
    main()
