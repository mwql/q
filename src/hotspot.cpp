// The packaged Arduino 2.x lwIP has no compiled IPv4 forwarding or NAPT.
// Handle only gateway traffic at lwIP's IPv4 input on its own TCP/IP thread.
#include "hotspot.h"
#include <WiFi.h>
#include <esp_netif.h>
#include <lwip/inet_chksum.h>
#include <lwip/netif.h>
#include <lwip/priv/tcpip_priv.h>
#include <dhcpserver/dhcpserver.h>

extern "C" err_t __real_ip4_input(pbuf*, netif*);

namespace {
struct Flow {
  uint32_t client, remote, lastUse;
  uint16_t sourcePort, remotePort;
  uint8_t protocol;
};
constexpr size_t kMaxFlows = 128;
constexpr uint16_t kFirstPort = 21000;
Flow flows[kMaxFlows]{};
netif* downstream = nullptr;
netif* upstream = nullptr;
bool sharing = false;  // Owned by the Arduino loop.

uint16_t word(const uint8_t* p) { return (uint16_t(p[0]) << 8) | p[1]; }
void setWord(uint8_t* p, uint16_t value) { p[0] = value >> 8; p[1] = value; }
uint32_t address(const uint8_t* data) {
  uint32_t value;
  memcpy(&value, data, 4);
  return value;
}

bool valid(const Flow& f, uint32_t now) {
  const uint32_t lifetime = f.protocol == 6 ? 600000 : 60000;
  return f.protocol && now - f.lastUse < lifetime;
}

int outbound(uint32_t client, uint16_t port, uint32_t remote, uint16_t remotePort,
             uint8_t proto, bool mayCreate, uint32_t now) {
  int vacant = -1;
  for (size_t i = 0; i < kMaxFlows; ++i) {
    const Flow& f = flows[i];
    if (!valid(f, now)) {
      if (vacant < 0) vacant = i;
    } else if (f.client == client && f.sourcePort == port && f.remote == remote &&
               f.remotePort == remotePort && f.protocol == proto) return i;
  }
  if (!mayCreate || vacant < 0) return -1;
  flows[vacant] = {client, remote, now, port, remotePort, proto};
  return vacant;
}

bool forward(pbuf* packet, netif* incoming) {
  if (!downstream || !upstream || (incoming != downstream && incoming != upstream)) return false;
  const bool outgoing = incoming == downstream;
  netif* target = outgoing ? upstream : downstream;
  uint8_t head[60];
  if (pbuf_copy_partial(packet, head, 20, 0) != 20 || head[0] != 0x45) return false;
  ip4_addr_t src{address(head + 12)}, dest{address(head + 16)};
  const ip4_addr_t* lan = netif_ip4_addr(downstream);
  const ip4_addr_t* wan = netif_ip4_addr(upstream);
  if (!wan->addr || !netif_is_up(target) || !netif_is_link_up(target)) return false;
  if (outgoing) {
    if (!ip4_addr_netcmp(&src, lan, netif_ip4_netmask(downstream)) || src.addr == lan->addr ||
        ip4_addr_netcmp(&dest, lan, netif_ip4_netmask(downstream)) || dest.addr == wan->addr ||
        ip4_addr_isbroadcast(&dest, incoming) || ip4_addr_ismulticast(&dest) || ip4_addr_isloopback(&dest)) return false;
  } else if (dest.addr != wan->addr) return false;

  const uint8_t proto = head[9];
  if (proto != 6 && proto != 17 && proto != 1) return false;
  const uint16_t length = word(head + 2);
  const uint8_t minimum = proto == 6 ? 20 : 8;
  if (head[8] <= 1 || (word(head + 6) & 0x3fff) || length < 20 + minimum ||
      length > packet->tot_len || length > target->mtu || inet_chksum(head, 20) != 0 ||
      pbuf_copy_partial(packet, head + 20, minimum, 20) != minimum) return false;
  const uint8_t* payload = head + 20;
  if (proto == 6 && ((payload[12] >> 4) < 5 || (payload[12] >> 4) * 4 > length - 20)) return false;
  if (proto == 17 && word(payload + 4) != length - 20) return false;
  if (proto == 1 && (payload[0] != (outgoing ? 8 : 0) || payload[1] != 0)) return false;
  const unsigned field = proto == 1 ? 4 : outgoing ? 0 : 2;
  const uint16_t port = word(payload + field);
  const uint16_t remotePort = proto == 1 ? 0 : word(payload + (outgoing ? 2 : 0));
  const uint32_t now = sys_now();
  int index;
  if (outgoing) {
    index = outbound(src.addr, port, dest.addr, remotePort, proto, proto != 6 || (payload[13] & 0x12) == 2, now);
    if (index < 0) return false;
  } else {
    if (port < kFirstPort || port >= kFirstPort + kMaxFlows) return false;
    index = port - kFirstPort;
    const Flow& f = flows[index];
    if (!valid(f, now) || f.protocol != proto || f.remote != src.addr || f.remotePort != remotePort) return false;
  }

  pbuf* frame = pbuf_alloc(PBUF_LINK, length, PBUF_RAM);
  if (!frame) return true;
  if (frame->len != length || pbuf_copy_partial(packet, frame->payload, length, 0) != length) {
    pbuf_free(frame);
    return true;
  }
  Flow& flow = flows[index];
  flow.lastUse = now;
  auto* ip = static_cast<uint8_t*>(frame->payload);
  if (outgoing) src = *wan;
  else dest.addr = flow.client;
  memcpy(ip + 12, &src.addr, 4);
  memcpy(ip + 16, &dest.addr, 4);
  --ip[8];
  setWord(ip + 10, 0);
  uint16_t sum = inet_chksum(ip, 20);
  memcpy(ip + 10, &sum, 2);
  uint8_t* segment = ip + 20;
  setWord(segment + field, outgoing ? kFirstPort + index : flow.sourcePort);
  const unsigned checksumField = proto == 6 ? 16 : proto == 17 ? 6 : 2;
  if (proto != 17 || word(segment + checksumField)) {
    setWord(segment + checksumField, 0);
    pbuf_remove_header(frame, 20);
    sum = proto == 1 ? inet_chksum_pbuf(frame) : inet_chksum_pseudo(frame, proto, length - 20, &src, &dest);
    if (proto == 17 && !sum) sum = 0xffff;
    memcpy(segment + checksumField, &sum, 2);
    pbuf_add_header(frame, 20);
  }
  target->output(target, frame, &dest);
  pbuf_free(frame);
  return true;
}

struct Change {
  tcpip_api_call_data call;
  int ap, sta;
};

err_t configure(tcpip_api_call_data* data) {
  const auto& args = *reinterpret_cast<Change*>(data);
  downstream = args.ap > 0 ? netif_get_by_index(args.ap) : nullptr;
  upstream = args.sta > 0 ? netif_get_by_index(args.sta) : nullptr;
  memset(flows, 0, sizeof(flows));
  return (args.ap == 0 || (downstream && upstream)) ? ERR_OK : ERR_IF;
}
} // namespace

extern "C" err_t __wrap_ip4_input(pbuf* p, netif* input) {
  if (!forward(p, input)) return __real_ip4_input(p, input);
  pbuf_free(p);
  return ERR_OK;
}

namespace Hotspot {
String networkName() {
  char ssid[20];
  snprintf(ssid, sizeof(ssid), "CYD-Hub-%04X", unsigned(ESP.getEfuseMac() >> 32) & 0xffff);
  return ssid;
}
bool active() { return sharing; }

void stop() {
  Change change{};
  tcpip_api_call(configure, &change.call);
  WiFi.softAPdisconnect(true);
  sharing = false;
}

bool start(IPAddress dns, const String& password) {
  if (sharing || WiFi.status() != WL_CONNECTED || !uint32_t(dns) || password.length() < 8) return false;
  IPAddress gateway;
  const IPAddress candidates[] = {IPAddress(192,168,71,1), IPAddress(172,28,71,1), IPAddress(10,77,71,1)};
  const uint32_t mask = WiFi.subnetMask();
  for (const auto& ip : candidates) {
    if ((uint32_t(ip) & mask) != (uint32_t(WiFi.localIP()) & mask)) { gateway = ip; break; }
  }
  if (!uint32_t(gateway)) return false;
  if (!WiFi.softAPConfig(gateway, gateway, IPAddress(255,255,255,0)) ||
      !WiFi.softAP(networkName().c_str(), password.c_str(), WiFi.channel(), false, 4)) {
    stop();
    return false;
  }
  auto* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!ap || !sta) { stop(); return false; }
  esp_netif_dns_info_t resolver{};
  resolver.ip.type = ESP_IPADDR_TYPE_V4;
  resolver.ip.u_addr.ip4.addr = dns;
  uint8_t offer = OFFER_DNS;
  const esp_err_t stopped = esp_netif_dhcps_stop(ap);
  if ((stopped != ESP_OK && stopped != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) ||
      esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &resolver) != ESP_OK ||
      esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer)) != ESP_OK ||
      esp_netif_dhcps_start(ap) != ESP_OK) { stop(); return false; }
  Change change{};
  change.ap = esp_netif_get_netif_impl_index(ap);
  change.sta = esp_netif_get_netif_impl_index(sta);
  if (change.ap <= 0 || change.sta <= 0 || tcpip_api_call(configure, &change.call) != ERR_OK) { stop(); return false; }
  sharing = true;
  return true;
}
} // namespace Hotspot
