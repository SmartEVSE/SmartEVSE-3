#!/usr/bin/env python3
# PlatformIO pre-build step: generate a self-signed TLS cert/key into data/ if absent.
#
# Why this exists (CWE-321 / CWE-798 remediation):
#   The HTTPS server reads data/cert.pem and data/key.pem (packed into the firmware via
#   mg_unpacked()). Previously these were committed to the repository, so every build and
#   every device shipped with the SAME private key -- anyone with the repo can impersonate
#   or MITM any unit. The key is now generated at build time and is .gitignore'd, so it is
#   no longer in version control. For real deployments, prefer a per-device key provisioned
#   at manufacture or first boot.
#
# Requires the `openssl` CLI (present in the standard PlatformIO/espressif build images).

Import("env")  # provided by PlatformIO's SCons runner
import os, subprocess

data_dir = os.path.join(env["PROJECT_DIR"], "data")
key = os.path.join(data_dir, "key.pem")
crt = os.path.join(data_dir, "cert.pem")

if os.path.exists(key) and os.path.exists(crt):
    print("gen_cert.py: data/cert.pem and data/key.pem already present, leaving them in place.")
else:
    os.makedirs(data_dir, exist_ok=True)
    print("gen_cert.py: generating a self-signed EC (prime256v1) cert/key into data/ (not committed)...")
    subprocess.check_call(["openssl", "ecparam", "-genkey", "-name", "prime256v1", "-noout", "-out", key])
    subprocess.check_call(["openssl", "req", "-new", "-x509", "-key", key, "-out", crt,
                           "-days", "3650", "-subj", "/CN=smartevse.local"])
    print("gen_cert.py: wrote data/key.pem and data/cert.pem")
