#!/usr/bin/env python3
"""fake_igd.py: a pretend UPnP router (IGD) on 127.0.0.1 for network tests, so they never touch the real one.

    tools/fake_igd.py <port>        then run the game with KOSMOS_UPNP_URL=http://127.0.0.1:<port>/rootDesc.xml

The game (net_connect.cpp) asks only this address when KOSMOS_UPNP_URL is set. It answers the WANIPConnection calls
Kosmos makes (GetExternalIPAddress, AddPortMapping, DeletePortMapping, GetGenericPortMappingEntry, GetStatusInfo).
For the test itself: GET /mappings lists the forwards (JSON); POST /add?port=&proto=&client=&desc= adds one (a
forward a crashed game left behind); GET /quit stops it."""
import json
import re
import sys
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 27440
SERVICE = "urn:schemas-upnp-org:service:WANIPConnection:1"
mappings = []   # {"ext": port, "proto": "TCP", "client": ip, "int": port, "desc": text, "lease": s}
lock = threading.Lock()

ROOT = f"""<?xml version="1.0"?>
<root xmlns="urn:schemas-upnp-org:device-1-0"><specVersion><major>1</major><minor>0</minor></specVersion>
<URLBase>http://127.0.0.1:{PORT}</URLBase>
<device><deviceType>urn:schemas-upnp-org:device:InternetGatewayDevice:1</deviceType><friendlyName>Kosmos test router</friendlyName>
<UDN>uuid:kosmos-fake-igd</UDN>
<deviceList><device><deviceType>urn:schemas-upnp-org:device:WANDevice:1</deviceType><UDN>uuid:kosmos-fake-wan</UDN>
<serviceList><service><serviceType>urn:schemas-upnp-org:service:WANCommonInterfaceConfig:1</serviceType>
<serviceId>urn:upnp-org:serviceId:WANCommonIFC1</serviceId><controlURL>/ctl/CmnIfCfg</controlURL><eventSubURL>/evt/CmnIfCfg</eventSubURL>
<SCPDURL>/WANCfg.xml</SCPDURL></service></serviceList>
<deviceList><device><deviceType>urn:schemas-upnp-org:device:WANConnectionDevice:1</deviceType><UDN>uuid:kosmos-fake-conn</UDN>
<serviceList><service><serviceType>{SERVICE}</serviceType><serviceId>urn:upnp-org:serviceId:WANIPConn1</serviceId>
<controlURL>/ctl/IPConn</controlURL><eventSubURL>/evt/IPConn</eventSubURL><SCPDURL>/WANIPCn.xml</SCPDURL></service></serviceList>
</device></deviceList></device></deviceList></device></root>"""


def soap(action, body):
    return (f'<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
            f's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:{action}Response xmlns:u="{SERVICE}">'
            f'{body}</u:{action}Response></s:Body></s:Envelope>')


def fault(code, text):
    return (f'<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body><s:Fault>'
            f'<faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail><UPnPError xmlns="urn:schemas-upnp-org:control-1-0">'
            f'<errorCode>{code}</errorCode><errorDescription>{text}</errorDescription></UPnPError></detail></s:Fault></s:Body></s:Envelope>')


def arg(xml, name):
    m = re.search(rf"<(?:\w+:)?{name}[^>]*>(.*?)</(?:\w+:)?{name}>", xml, re.S)
    return m.group(1).strip() if m else ""


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, code, text, ctype="text/xml"):
        b = text.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        if self.path.startswith("/rootDesc.xml"):
            return self.send(200, ROOT)
        if self.path.startswith("/mappings"):
            with lock:
                return self.send(200, json.dumps(mappings), "application/json")
        if self.path.startswith("/quit"):
            self.send(200, "bye", "text/plain")
            threading.Thread(target=srv.shutdown).start()
            return
        self.send(404, "")

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0") or 0)
        body = self.rfile.read(n).decode(errors="replace")
        if self.path.startswith("/add"):
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            with lock:
                mappings.append({"ext": int(q["port"][0]), "proto": q.get("proto", ["UDP"])[0], "client": q.get("client", ["127.0.0.1"])[0],
                                 "int": int(q["port"][0]), "desc": q.get("desc", ["Kosmos"])[0], "lease": 0})
            return self.send(200, "ok", "text/plain")
        action = (self.headers.get("SOAPAction", "") or "").strip('"').split("#")[-1]
        with lock:
            if action == "GetExternalIPAddress":
                return self.send(200, soap(action, "<NewExternalIPAddress>203.0.113.7</NewExternalIPAddress>"))
            if action == "GetStatusInfo":
                return self.send(200, soap(action, "<NewConnectionStatus>Connected</NewConnectionStatus><NewLastConnectionError>ERROR_NONE</NewLastConnectionError><NewUptime>100</NewUptime>"))
            if action == "GetConnectionTypeInfo":
                return self.send(200, soap(action, "<NewConnectionType>IP_Routed</NewConnectionType><NewPossibleConnectionTypes>IP_Routed</NewPossibleConnectionTypes>"))
            if action == "AddPortMapping":
                ext, proto = int(arg(body, "NewExternalPort")), arg(body, "NewProtocol")
                mappings[:] = [m for m in mappings if not (m["ext"] == ext and m["proto"] == proto)]
                mappings.append({"ext": ext, "proto": proto, "client": arg(body, "NewInternalClient"), "int": int(arg(body, "NewInternalPort")),
                                 "desc": arg(body, "NewPortMappingDescription"), "lease": int(arg(body, "NewLeaseDuration") or 0)})
                return self.send(200, soap(action, ""))
            if action == "DeletePortMapping":
                ext, proto = int(arg(body, "NewExternalPort")), arg(body, "NewProtocol")
                before = len(mappings)
                mappings[:] = [m for m in mappings if not (m["ext"] == ext and m["proto"] == proto)]
                return self.send(200, soap(action, "")) if len(mappings) < before else self.send(500, fault(714, "NoSuchEntryInArray"))
            if action == "GetGenericPortMappingEntry":
                i = int(arg(body, "NewPortMappingIndex") or 0)
                if i >= len(mappings):
                    return self.send(500, fault(713, "SpecifiedArrayIndexInvalid"))
                m = mappings[i]
                return self.send(200, soap(action, f"<NewRemoteHost></NewRemoteHost><NewExternalPort>{m['ext']}</NewExternalPort><NewProtocol>{m['proto']}</NewProtocol>"
                                                   f"<NewInternalPort>{m['int']}</NewInternalPort><NewInternalClient>{m['client']}</NewInternalClient><NewEnabled>1</NewEnabled>"
                                                   f"<NewPortMappingDescription>{m['desc']}</NewPortMappingDescription><NewLeaseDuration>{m['lease']}</NewLeaseDuration>"))
        self.send(500, fault(401, "Invalid Action"))


srv = ThreadingHTTPServer(("127.0.0.1", PORT), H)
print(f"fake IGD on http://127.0.0.1:{PORT}/rootDesc.xml", flush=True)
srv.serve_forever()
