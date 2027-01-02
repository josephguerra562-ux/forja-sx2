# SPDX-License-Identifier: GPL-3.0+
"""Forja SX2 (630 en la app): el servidor de mentira de entrar.cpp. Solo escucha en esta PC y no conoce ninguna cuenta de verdad.

La clave de cada pedido se compara con la que tools/logros/claves.txt dice para ese usuario; el usuario que empieza por "modo-" pide una
respuesta rara: 401 sin código, 403, 429, 502 en HTML, vacía, cortada, y un certificado (eso lo hace entrar.cpp)."""
import json, sys, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

CLAVES = dict(linea.rstrip("\n").split("\t", 1) for linea in open(sys.argv[2], encoding="utf-8", newline="\n"))


class Mesa(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def responde(self, cuerpo, codigo=200, falta=0):
        datos = cuerpo if isinstance(cuerpo, bytes) else json.dumps(cuerpo).encode()
        self.send_response(codigo)
        self.send_header("Content-Length", str(len(datos) + falta))
        self.end_headers()
        self.wfile.write(datos)
        self.close_connection = True

    def do_POST(self):
        cuerpo = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode("ascii")  # lo que no sea ASCII aquí es un error nuestro
        q = urllib.parse.parse_qs(cuerpo, keep_blank_values=True, strict_parsing=True, encoding="utf-8", errors="strict")
        u, p = q["u"][0], q.get("p", [""])[0]
        if q["r"] != ["login2"] or self.headers.get("Content-Type") != "application/x-www-form-urlencoded" or self.path != "/dorequest.php":
            return self.responde(dict(Success=False, Error="pedido raro"), 422)
        mala = dict(Success=False, Status=401, Code="invalid_credentials", Error="Invalid user/password combination. Please try again.")
        if u == "modo-401":
            return self.responde(dict(Success=False, Error="Unauthenticated."), 401)
        if u == "modo-403":
            return self.responde(dict(Success=False, Status=403, Code="access_denied", Error="Access denied. Please verify your email address."), 403)
        if u == "modo-429":
            return self.responde(dict(message="Too Many Attempts."), 429)
        if u == "modo-502":
            return self.responde(b"<html><head><title>502 Bad Gateway</title></head></html>", 502)
        if u == "modo-vacia":
            return self.responde(b"", 200)
        if u == "modo-cortada":
            return self.responde(b'{"Success":true,"User":"x","Tok', 200, 50)
        if CLAVES.get(u) != p:
            return self.responde(mala, 401)
        return self.responde(dict(Success=True, User=u, Token="llave-de-" + u, Score=0, SoftcoreScore=5, Messages=0, Permissions=1, AccountType="Registered"))


s = ThreadingHTTPServer(("127.0.0.1", 0), Mesa)
open(sys.argv[1], "w").write(str(s.server_address[1]))
s.serve_forever()
