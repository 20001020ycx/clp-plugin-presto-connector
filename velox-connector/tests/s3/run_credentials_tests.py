"""Run the SDK tests with isolated profiles and a loopback container credential endpoint."""

import json
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer


class CredentialsHandler(BaseHTTPRequestHandler):
    """Serve synthetic credentials and count the SDK's requests to the refresh endpoint."""

    requests = 0

    def do_GET(self) -> None:
        """Return an expired session on the first refresh request and a valid one thereafter."""
        lifetime = 3600
        if self.path == "/credentials":
            CredentialsHandler.requests += 1
            # Force a refresh without relying on a narrow pre-expiry window.
            if CredentialsHandler.requests == 1:
                lifetime = -60
        attempt = CredentialsHandler.requests
        expiration = time.gmtime(time.time() + lifetime)
        response = json.dumps(
            {
                "AccessKeyId": f"id-{attempt}",
                "SecretAccessKey": f"secret-{attempt}",
                "Token": "" if self.path == "/missing-token" else f"token-{attempt}",
                "Expiration": time.strftime("%Y-%m-%dT%H:%M:%SZ", expiration),
            }
        ).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)


def run_test(name: str, env: "dict[str, str]") -> None:
    """Run one case in a fresh process so the SDK only sees that case's environment."""
    subprocess.run([sys.argv[1], f"--gtest_filter=CredentialsTest.{name}"], env=env, check=True)


def main() -> None:
    """Run the credential tests without using the worker's AWS profiles or metadata service."""
    with tempfile.TemporaryDirectory() as home:
        env = {
            "CLP_TEST_ISOLATED_AWS": "1",
            "HOME": home,
            "AWS_EC2_METADATA_DISABLED": "true",
            "AWS_REGION": "us-east-1",
        }
        run_test("missingCredentials", env)
        run_test(
            "staticEnvironmentKeys",
            {
                **env,
                "AWS_ACCESS_KEY_ID": "example-id",
                "AWS_SECRET_ACCESS_KEY": "example-secret",
            },
        )
        with HTTPServer(("127.0.0.1", 0), CredentialsHandler) as server:
            endpoint = f"http://127.0.0.1:{server.server_port}"
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                env["AWS_CONTAINER_CREDENTIALS_FULL_URI"] = f"{endpoint}/missing-token"
                run_test("missingSessionToken", env)
                env["AWS_CONTAINER_CREDENTIALS_FULL_URI"] = f"{endpoint}/credentials"
                run_test("refresh", env)
            finally:
                server.shutdown()
        expected_fetches = 2  # The initial expired session and one refresh.
        if CredentialsHandler.requests != expected_fetches:
            msg = f"Expected {expected_fetches} fetches, got {CredentialsHandler.requests}"
            raise RuntimeError(msg)


if __name__ == "__main__":
    main()
