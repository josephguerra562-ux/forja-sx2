# Forja SX2: checks tools/lan/clave.cpp's output against Python's hashlib and hmac.
import hashlib
import hmac
import subprocess
import sys

lines = [l.split() for l in subprocess.run([sys.argv[1]], capture_output=True, text=True, check=True).stdout.splitlines()]
sha = [l[1] for l in lines if l[0] == "sha"]
mac = [l[1] for l in lines if l[0] == "hmac"]
rest = {l[0]: l[1] for l in lines if l[0] not in ("sha", "hmac")}
text = b""
for i in range(200):
    assert sha[i] == hashlib.sha256(text).hexdigest(), i
    assert mac[i] == hmac.new(text, b"Forja", hashlib.sha256).hexdigest(), i
    text += bytes([97 + i % 26])
key = hashlib.pbkdf2_hmac("sha256", b"clave de la sala", b"Forja SX2 Sala LAN", 4096)
assert rest["stretch"] == key.hex()
address = bytes([10, 0, 0, 2, 160, 60])
number = hmac.new(bytes([7]) + bytes(31), address + (1000).to_bytes(8, "little"), hashlib.sha256).digest()[:16]
assert rest["number"] == number.hex()
assert rest["proof"] == hmac.new(key, number + bytes([0, 4, 31, 1, 2, 3]) + b"SLES-51511", hashlib.sha256).hexdigest()
assert rest["rules"] == "ok"
print("clave: ok (400 sumas, la clave estirada, el numero, la prueba y las reglas)")
