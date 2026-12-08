/*
 * Mini stack de red en userspace para seL4test (sin hardware).
 *
 * Implementa, en una sola unidad de compilación y sin dependencias fuera de
 * libc, las capas Ethernet / ARP / IPv4 / UDP con parsing defensivo:
 *
 *   - Todos los campos multi-byte de la red son big-endian; se convierten
 *     explícitamente con helpers propios (no se asume alineación ni se hace
 *     cast de punteros a structs).
 *   - Cada parser valida longitudes antes de leer: longitud mínima de la
 *     cabecera, ihl >= 5, total_len >= hlen, total_len <= bytes disponibles,
 *     udp_len >= 8 y udp_len <= payload IPv4. Nunca escribe fuera de las
 *     estructuras de salida ni lee fuera del buffer recibido.
 *   - Checksums one's-complement de 16 bits: IPv4 sobre la cabecera y UDP
 *     sobre el pseudo-header + segmento (checksum 0 = "sin checksum" en
 *     IPv4/UDP, según RFC 768).
 *
 * El test (DEFINE_TEST) es puramente de lógica: no toca hardware ni el
 * kernel. Simula un cable/loopback entre dos buffers (ns_wire_t) y un stack
 * (ns_ctx_t) que procesa lo que él mismo emitió, responde ARP y valida el
 * echo UDP.
 *
 * Ubicación prevista dentro del árbol:
 *   projects/sel4test/apps/sel4test-tests/src/tests/netstack.c
 * (CMake hace GLOB de los .c de src/tests). Se incluye <sel4test/test.h> en vez de
 * ../helpers.h porque este test no usa hilos helper; así también compila
 * fuera de esa ruta con los mismos INCLUDES.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <sel4test/test.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Constantes de protocolo                                             */
/* ------------------------------------------------------------------ */

#define NS_ETH_ALEN       6
#define NS_ETH_HDR_LEN    14
#define NS_ARP_LEN        28
#define NS_IPV4_MIN_HDR   20
#define NS_UDP_HDR_LEN    8
#define NS_MAX_FRAME      128

#define NS_ETHERTYPE_IPV4 0x0800
#define NS_ETHERTYPE_ARP  0x0806

#define NS_IPPROTO_UDP    17

#define NS_ARP_HTYPE_ETH  1
#define NS_ARP_OP_REQUEST 1
#define NS_ARP_OP_REPLY   2

/* Direcciones de ejemplo: MACs locales 02:00:... y 10.0.0.1/2. */
static const uint8_t NS_MAC_A[NS_ETH_ALEN]     = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
static const uint8_t NS_MAC_B[NS_ETH_ALEN]     = {0x02, 0x00, 0x00, 0x00, 0x00, 0x02};
static const uint8_t NS_MAC_BCAST[NS_ETH_ALEN] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static const uint8_t NS_MAC_ZERO[NS_ETH_ALEN]  = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

#define NS_IP_A 0x0a000001u /* 10.0.0.1 */
#define NS_IP_B 0x0a000002u /* 10.0.0.2 */

/* ------------------------------------------------------------------ */
/* Errores                                                             */
/* ------------------------------------------------------------------ */

typedef enum {
    NS_OK = 0,
    NS_ERR_ARG,       /* puntero nulo o argumento inválido                */
    NS_ERR_SHORT,     /* buffer más corto que la cabecera mínima          */
    NS_ERR_HDR,       /* cabecera malformada (versión, ihl, hlen, ...)    */
    NS_ERR_LEN,       /* longitudes internas inconsistentes o truncado    */
    NS_ERR_CSUM,      /* checksum inválido                               */
    NS_ERR_ETHERTYPE, /* ethertype no soportado                          */
    NS_ERR_PROTO,     /* protocolo/operación no soportada o fragmentado   */
} ns_err_t;

/* ------------------------------------------------------------------ */
/* Byte order                                                          */
/*                                                                     */
/* La red es big-endian ("network order"). En x86-64 el host es        */
/* little-endian, por eso nunca se castea memoria a uint16_t/uint32_t:  */
/* se lee byte a byte.                                                  */
/* ------------------------------------------------------------------ */

static uint16_t ns_be16_load(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t ns_be32_load(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t ns_le16_load(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[1] << 8) | (uint16_t)p[0]);
}

static uint32_t ns_le32_load(const uint8_t *p)
{
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[1] << 8) | (uint32_t)p[0];
}

static void ns_be16_store(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void ns_be32_store(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void ns_le16_store(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t ns_bswap16(uint16_t v)
{
    return (uint16_t)(((v >> 8) & 0xffu) | ((v & 0xffu) << 8));
}

/* ------------------------------------------------------------------ */
/* Checksums one's-complement (RFC 1071)                                */
/* ------------------------------------------------------------------ */

/* Suma 16 bits big-endian; si len es impar se rellena con cero. */
static uint32_t ns_sum16(const uint8_t *data, size_t len, uint32_t sum)
{
    while (len > 1) {
        sum += ((uint32_t)data[0] << 8) | (uint32_t)data[1];
        data += 2;
        len -= 2;
    }
    if (len != 0) {
        sum += (uint32_t)data[0] << 8;
    }
    return sum;
}

/* Pliega los acarreos de 32 a 16 bits. */
static uint16_t ns_fold(uint32_t sum)
{
    while ((sum >> 16) != 0) {
        sum = (sum & 0xffffu) + (sum >> 16);
    }
    return (uint16_t)sum;
}

/* Checksum a insertar en el campo (complemento a uno de la suma). */
static uint16_t ns_csum16(const uint8_t *data, size_t len)
{
    return (uint16_t)~ns_fold(ns_sum16(data, len, 0));
}

/* Una cabecera con su checksum ya insertado suma 0xffff si es válida. */
static bool ns_ipv4_csum_ok(const uint8_t *hdr, size_t hlen)
{
    return ns_fold(ns_sum16(hdr, hlen, 0)) == 0xffff;
}

/* Suma del pseudo-header IPv4 + segmento UDP (con su checksum incluido). */
static uint32_t ns_udp_sum(uint32_t src, uint32_t dst, const uint8_t *seg, size_t seg_len)
{
    uint8_t pseudo[12];

    ns_be32_store(pseudo, src);
    ns_be32_store(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = NS_IPPROTO_UDP;
    ns_be16_store(pseudo + 10, (uint16_t)seg_len);

    return ns_sum16(seg, seg_len, ns_sum16(pseudo, sizeof(pseudo), 0));
}

/* Checksum UDP a insertar (0 se transmite como 0xffff, RFC 768). */
static uint16_t ns_udp_csum(uint32_t src, uint32_t dst, const uint8_t *seg, size_t seg_len)
{
    uint16_t c = (uint16_t)~ns_fold(ns_udp_sum(src, dst, seg, seg_len));
    return c != 0 ? c : 0xffff;
}

static bool ns_udp_csum_ok(uint32_t src, uint32_t dst, const uint8_t *seg, size_t seg_len)
{
    return ns_fold(ns_udp_sum(src, dst, seg, seg_len)) == 0xffff;
}

/* ------------------------------------------------------------------ */
/* Cabeceras y vista de paquete                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
} ns_slice_t;

typedef struct {
    uint8_t dst[NS_ETH_ALEN];
    uint8_t src[NS_ETH_ALEN];
    uint16_t ethertype;
} ns_eth_hdr_t;

typedef struct {
    uint16_t htype;
    uint16_t ptype;
    uint8_t hlen;
    uint8_t plen;
    uint16_t oper;
    uint8_t sha[NS_ETH_ALEN];
    uint32_t spa;
    uint8_t tha[NS_ETH_ALEN];
    uint32_t tpa;
} ns_arp_t;

typedef struct {
    uint8_t version;
    uint8_t ihl;
    uint8_t dscp;
    uint16_t total_len;
    uint16_t id;
    uint16_t flags_frag;
    uint8_t ttl;
    uint8_t proto;
    uint16_t hdr_csum;
    uint32_t src;
    uint32_t dst;
    ns_slice_t hdr;     /* ihl * 4 bytes dentro del paquete   */
    ns_slice_t payload; /* total_len - hlen                  */
} ns_ipv4_t;

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t len;
    uint16_t csum;
    ns_slice_t segment; /* cabecera UDP + payload, len bytes  */
    ns_slice_t payload;
} ns_udp_t;

/* Resultado del demultiplexado Ethernet. */
typedef struct {
    ns_eth_hdr_t eth;
    uint16_t ethertype;
    bool has_arp;
    ns_arp_t arp;
    bool has_ipv4;
    ns_ipv4_t ip;
    bool has_udp;
    ns_udp_t udp;
} ns_packet_t;

/* ------------------------------------------------------------------ */
/* Parsers                                                             */
/*                                                                     */
/* Regla: primero longitud, después contenido; nunca se escribe en la  */
/* salida antes de haber validado que el buffer alcanza.                */
/* ------------------------------------------------------------------ */

static ns_err_t ns_eth_parse(ns_slice_t *s, ns_eth_hdr_t *hdr, ns_slice_t *payload)
{
    if (s == NULL || hdr == NULL || payload == NULL) {
        return NS_ERR_ARG;
    }
    if (s->len < NS_ETH_HDR_LEN) {
        return NS_ERR_SHORT;
    }

    memcpy(hdr->dst, s->data, NS_ETH_ALEN);
    memcpy(hdr->src, s->data + NS_ETH_ALEN, NS_ETH_ALEN);
    hdr->ethertype = ns_be16_load(s->data + 12);

    payload->data = s->data + NS_ETH_HDR_LEN;
    payload->len = s->len - NS_ETH_HDR_LEN;
    return NS_OK;
}

static ns_err_t ns_arp_parse(const ns_slice_t *s, ns_arp_t *out)
{
    if (s == NULL || out == NULL) {
        return NS_ERR_ARG;
    }
    if (s->len < NS_ARP_LEN) {
        return NS_ERR_SHORT;
    }

    out->htype = ns_be16_load(s->data + 0);
    out->ptype = ns_be16_load(s->data + 2);
    out->hlen = s->data[4];
    out->plen = s->data[5];
    out->oper = ns_be16_load(s->data + 6);
    memcpy(out->sha, s->data + 8, NS_ETH_ALEN);
    out->spa = ns_be32_load(s->data + 14);
    memcpy(out->tha, s->data + 18, NS_ETH_ALEN);
    out->tpa = ns_be32_load(s->data + 24);

    /* Sólo Ethernet + IPv4 (lo que este stack soporta). */
    if (out->htype != NS_ARP_HTYPE_ETH || out->ptype != NS_ETHERTYPE_IPV4 ||
        out->hlen != NS_ETH_ALEN || out->plen != 4) {
        return NS_ERR_HDR;
    }
    if (out->oper != NS_ARP_OP_REQUEST && out->oper != NS_ARP_OP_REPLY) {
        return NS_ERR_PROTO;
    }
    return NS_OK;
}

static ns_err_t ns_ipv4_parse(const ns_slice_t *s, ns_ipv4_t *out)
{
    if (s == NULL || out == NULL) {
        return NS_ERR_ARG;
    }
    if (s->len < NS_IPV4_MIN_HDR) {
        return NS_ERR_SHORT;
    }

    uint8_t ver_ihl = s->data[0];
    if ((ver_ihl >> 4) != 4) {
        return NS_ERR_HDR;
    }
    uint8_t ihl = ver_ihl & 0x0fu;
    if (ihl < 5) {
        return NS_ERR_HDR;
    }
    size_t hlen = (size_t)ihl * 4;
    if (hlen > s->len) {
        return NS_ERR_SHORT;
    }
    uint16_t total = ns_be16_load(s->data + 2);
    if (total < hlen) {
        return NS_ERR_LEN;
    }
    if ((size_t)total > s->len) {
        return NS_ERR_LEN; /* el paquete dice ser más largo de lo que llegó */
    }
    if (!ns_ipv4_csum_ok(s->data, hlen)) {
        return NS_ERR_CSUM;
    }

    out->version = 4;
    out->ihl = ihl;
    out->dscp = s->data[1];
    out->total_len = total;
    out->id = ns_be16_load(s->data + 4);
    out->flags_frag = ns_be16_load(s->data + 6);
    out->ttl = s->data[8];
    out->proto = s->data[9];
    out->hdr_csum = ns_be16_load(s->data + 10);
    out->src = ns_be32_load(s->data + 12);
    out->dst = ns_be32_load(s->data + 16);
    out->hdr.data = s->data;
    out->hdr.len = hlen;
    out->payload.data = s->data + hlen;
    out->payload.len = (size_t)total - hlen;
    return NS_OK;
}

static ns_err_t ns_udp_parse(const ns_ipv4_t *ip, ns_udp_t *out)
{
    if (ip == NULL || out == NULL) {
        return NS_ERR_ARG;
    }
    if (ip->proto != NS_IPPROTO_UDP) {
        return NS_ERR_PROTO;
    }
    /* Un fragmento (MF u offset != 0) no contiene un datagrama UDP entero. */
    if ((ip->flags_frag & 0x3fffu) != 0) {
        return NS_ERR_PROTO;
    }
    if (ip->payload.len < NS_UDP_HDR_LEN) {
        return NS_ERR_SHORT;
    }

    const uint8_t *p = ip->payload.data;
    uint16_t ulen = ns_be16_load(p + 4);
    if (ulen < NS_UDP_HDR_LEN) {
        return NS_ERR_LEN;
    }
    if ((size_t)ulen > ip->payload.len) {
        return NS_ERR_LEN; /* UDP dice ser más largo que el payload IPv4 */
    }

    out->src_port = ns_be16_load(p + 0);
    out->dst_port = ns_be16_load(p + 2);
    out->len = ulen;
    out->csum = ns_be16_load(p + 6);
    /* En IPv4 el checksum UDP 0 significa "no calculado" (RFC 768). */
    if (out->csum != 0 && !ns_udp_csum_ok(ip->src, ip->dst, p, ulen)) {
        return NS_ERR_CSUM;
    }
    out->segment.data = p;
    out->segment.len = ulen;
    out->payload.data = p + NS_UDP_HDR_LEN;
    out->payload.len = (size_t)ulen - NS_UDP_HDR_LEN;
    return NS_OK;
}

/*
 * Demultiplexa un frame Ethernet completo.
 * - Ethertype desconocido: NS_ERR_ETHERTYPE.
 * - ARP malformado: error de ARP.
 * - IPv4 válido con proto UDP: error de UDP si el datagrama está mal.
 * - IPv4 válido con otro proto: NS_OK con has_ipv4 y sin has_udp.
 */
static ns_err_t ns_net_parse(const uint8_t *buf, size_t len, ns_packet_t *out)
{
    if (buf == NULL || out == NULL) {
        return NS_ERR_ARG;
    }
    memset(out, 0, sizeof(*out));

    ns_slice_t s = {buf, len};
    ns_slice_t payload;
    ns_err_t err = ns_eth_parse(&s, &out->eth, &payload);
    if (err != NS_OK) {
        return err;
    }
    out->ethertype = out->eth.ethertype;

    switch (out->ethertype) {
    case NS_ETHERTYPE_ARP:
        err = ns_arp_parse(&payload, &out->arp);
        if (err == NS_OK) {
            out->has_arp = true;
        }
        return err;

    case NS_ETHERTYPE_IPV4:
        err = ns_ipv4_parse(&payload, &out->ip);
        if (err != NS_OK) {
            return err;
        }
        out->has_ipv4 = true;
        if (out->ip.proto == NS_IPPROTO_UDP) {
            err = ns_udp_parse(&out->ip, &out->udp);
            if (err != NS_OK) {
                return err;
            }
            out->has_udp = true;
        }
        return NS_OK;

    default:
        return NS_ERR_ETHERTYPE;
    }
}

/* ------------------------------------------------------------------ */
/* Constructores de paquetes                                           */
/* ------------------------------------------------------------------ */

static size_t ns_eth_build(uint8_t *buf, size_t cap,
                           const uint8_t dst[NS_ETH_ALEN],
                           const uint8_t src[NS_ETH_ALEN],
                           uint16_t ethertype)
{
    if (buf == NULL || dst == NULL || src == NULL || cap < NS_ETH_HDR_LEN) {
        return 0;
    }
    memcpy(buf, dst, NS_ETH_ALEN);
    memcpy(buf + NS_ETH_ALEN, src, NS_ETH_ALEN);
    ns_be16_store(buf + 12, ethertype);
    return NS_ETH_HDR_LEN;
}

static size_t ns_arp_build(uint8_t *buf, size_t cap, uint16_t oper,
                           const uint8_t sha[NS_ETH_ALEN], uint32_t spa,
                           const uint8_t tha[NS_ETH_ALEN], uint32_t tpa)
{
    if (buf == NULL || sha == NULL || tha == NULL || cap < NS_ARP_LEN) {
        return 0;
    }
    ns_be16_store(buf + 0, NS_ARP_HTYPE_ETH);
    ns_be16_store(buf + 2, NS_ETHERTYPE_IPV4);
    buf[4] = NS_ETH_ALEN;
    buf[5] = 4;
    ns_be16_store(buf + 6, oper);
    memcpy(buf + 8, sha, NS_ETH_ALEN);
    ns_be32_store(buf + 14, spa);
    memcpy(buf + 18, tha, NS_ETH_ALEN);
    ns_be32_store(buf + 24, tpa);
    return NS_ARP_LEN;
}

static size_t ns_arp_frame_build(uint8_t *buf, size_t cap, uint16_t oper,
                                 const uint8_t eth_dst[NS_ETH_ALEN],
                                 const uint8_t eth_src[NS_ETH_ALEN],
                                 const uint8_t sha[NS_ETH_ALEN], uint32_t spa,
                                 const uint8_t tha[NS_ETH_ALEN], uint32_t tpa)
{
    if (buf == NULL || cap < NS_ETH_HDR_LEN + NS_ARP_LEN) {
        return 0;
    }
    size_t eth_len = ns_eth_build(buf, cap, eth_dst, eth_src, NS_ETHERTYPE_ARP);
    if (eth_len == 0) {
        return 0;
    }
    size_t arp_len = ns_arp_build(buf + eth_len, cap - eth_len, oper, sha, spa, tha, tpa);
    return arp_len == 0 ? 0 : eth_len + arp_len;
}

static size_t ns_ipv4_build(uint8_t *buf, size_t cap, uint16_t id,
                            uint32_t src, uint32_t dst, uint8_t proto,
                            const uint8_t *payload, size_t payload_len)
{
    const size_t hlen = NS_IPV4_MIN_HDR;

    if (buf == NULL || (payload == NULL && payload_len != 0) || cap < hlen) {
        return 0;
    }
    if (payload_len > cap - hlen || payload_len > (size_t)(0xffffu - hlen)) {
        return 0;
    }

    buf[0] = 0x45; /* version 4, ihl 5 */
    buf[1] = 0;
    ns_be16_store(buf + 2, (uint16_t)(hlen + payload_len));
    ns_be16_store(buf + 4, id);
    ns_be16_store(buf + 6, 0x4000); /* DF */
    buf[8] = 64;                   /* ttl */
    buf[9] = proto;
    ns_be16_store(buf + 10, 0); /* checksum se calcula al final */
    ns_be32_store(buf + 12, src);
    ns_be32_store(buf + 16, dst);

    /* memmove: el payload puede estar ya en su lugar final (buf + hlen). */
    if (payload_len != 0) {
        memmove(buf + hlen, payload, payload_len);
    }
    ns_be16_store(buf + 10, ns_csum16(buf, hlen));
    return hlen + payload_len;
}

static size_t ns_udp_build(uint8_t *buf, size_t cap, uint32_t src, uint32_t dst,
                           uint16_t sport, uint16_t dport,
                           const uint8_t *payload, size_t payload_len)
{
    if (buf == NULL || (payload == NULL && payload_len != 0) || cap < NS_UDP_HDR_LEN) {
        return 0;
    }
    if (payload_len > cap - NS_UDP_HDR_LEN ||
        payload_len > (size_t)(0xffffu - NS_UDP_HDR_LEN)) {
        return 0;
    }

    ns_be16_store(buf + 0, sport);
    ns_be16_store(buf + 2, dport);
    ns_be16_store(buf + 4, (uint16_t)(NS_UDP_HDR_LEN + payload_len));
    ns_be16_store(buf + 6, 0);
    if (payload_len != 0) {
        memmove(buf + NS_UDP_HDR_LEN, payload, payload_len);
    }
    ns_be16_store(buf + 6, ns_udp_csum(src, dst, buf, NS_UDP_HDR_LEN + payload_len));
    return NS_UDP_HDR_LEN + payload_len;
}

static size_t ns_udp_frame_build(uint8_t *buf, size_t cap,
                                 const uint8_t eth_dst[NS_ETH_ALEN],
                                 const uint8_t eth_src[NS_ETH_ALEN],
                                 uint32_t src_ip, uint32_t dst_ip,
                                 uint16_t sport, uint16_t dport,
                                 const uint8_t *payload, size_t payload_len)
{
    if (buf == NULL || cap < NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR + NS_UDP_HDR_LEN) {
        return 0;
    }
    size_t eth_len = ns_eth_build(buf, cap, eth_dst, eth_src, NS_ETHERTYPE_IPV4);
    if (eth_len == 0) {
        return 0;
    }
    uint8_t *ip = buf + eth_len;
    size_t ip_cap = cap - eth_len;

    size_t udp_len = ns_udp_build(ip + NS_IPV4_MIN_HDR, ip_cap - NS_IPV4_MIN_HDR,
                                 src_ip, dst_ip, sport, dport, payload, payload_len);
    if (udp_len == 0) {
        return 0;
    }
    size_t ip_len = ns_ipv4_build(ip, ip_cap, 0x1234, src_ip, dst_ip,
                                 NS_IPPROTO_UDP, ip + NS_IPV4_MIN_HDR, udp_len);
    if (ip_len == 0) {
        return 0;
    }
    return eth_len + ip_len;
}

/* Recalcula el checksum IPv4 de una cabecera ya construida/mutada. */
static void ns_ipv4_csum_update(uint8_t *ip)
{
    size_t hlen = (size_t)(ip[0] & 0x0fu) * 4;
    ns_be16_store(ip + 10, 0);
    ns_be16_store(ip + 10, ns_csum16(ip, hlen));
}

/* ------------------------------------------------------------------ */
/* "Cable" de loopback: dos buffers (TX del emisor / RX del receptor)   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t data[NS_MAX_FRAME];
    size_t len;
    bool full;
} ns_wire_t;

static void ns_wire_init(ns_wire_t *w)
{
    memset(w, 0, sizeof(*w));
}

/* El emisor deposita un frame (como el DMA de un NIC). Un solo frame. */
static ns_err_t ns_wire_send(ns_wire_t *w, const uint8_t *frame, size_t len)
{
    if (w == NULL || frame == NULL) {
        return NS_ERR_ARG;
    }
    if (w->full) {
        return NS_ERR_LEN; /* cable ocupado: el frame se descarta */
    }
    if (len > sizeof(w->data)) {
        return NS_ERR_LEN;
    }
    memcpy(w->data, frame, len);
    w->len = len;
    w->full = true;
    return NS_OK;
}

/* El receptor retira el frame del cable. */
static ns_err_t ns_wire_recv(ns_wire_t *w, uint8_t *out, size_t cap, size_t *out_len)
{
    if (w == NULL || out == NULL || out_len == NULL) {
        return NS_ERR_ARG;
    }
    if (!w->full) {
        return NS_ERR_SHORT; /* no hay nada en el cable */
    }
    if (w->len > cap) {
        return NS_ERR_LEN;
    }
    memcpy(out, w->data, w->len);
    *out_len = w->len;
    w->len = 0;
    w->full = false;
    return NS_OK;
}

/* ------------------------------------------------------------------ */
/* Stack mínimo: recibe frames y responde ARP (como haría un servidor)  */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t frames_rx;
    uint32_t frames_dropped;
    uint32_t arp_requests;
    uint32_t arp_replies;
    uint32_t udp_datagrams;
    uint32_t udp_payload_bytes;
} ns_stats_t;

typedef struct {
    uint8_t mac[NS_ETH_ALEN];
    uint32_t ip;
    ns_stats_t stats;
    uint8_t tx[NS_MAX_FRAME]; /* salida pendiente que el NIC retiraría */
    size_t tx_len;
} ns_ctx_t;

static void ns_ctx_init(ns_ctx_t *ctx, const uint8_t mac[NS_ETH_ALEN], uint32_t ip)
{
    memset(ctx, 0, sizeof(*ctx));
    memcpy(ctx->mac, mac, NS_ETH_ALEN);
    ctx->ip = ip;
}

/*
 * Procesa un frame recibido del "NIC". Si es un ARP request para nuestra IP,
 * deja la respuesta en ctx->tx (el driver la transmitiría después).
 * Devuelve el error de parsing o NS_OK.
 */
static ns_err_t ns_stack_rx(ns_ctx_t *ctx, const uint8_t *frame, size_t len)
{
    ns_packet_t pkt;
    ns_err_t err;

    if (ctx == NULL || frame == NULL) {
        return NS_ERR_ARG;
    }
    ctx->tx_len = 0;

    err = ns_net_parse(frame, len, &pkt);
    if (err != NS_OK) {
        ctx->stats.frames_dropped++;
        return err;
    }
    ctx->stats.frames_rx++;

    if (pkt.has_arp) {
        if (pkt.arp.oper == NS_ARP_OP_REQUEST) {
            if (pkt.arp.tpa == ctx->ip) {
                ctx->stats.arp_requests++;
                ctx->tx_len = ns_arp_frame_build(ctx->tx, sizeof(ctx->tx),
                                                 NS_ARP_OP_REPLY,
                                                 pkt.arp.sha, ctx->mac,
                                                 ctx->mac, ctx->ip,
                                                 pkt.arp.sha, pkt.arp.spa);
            }
        } else {
            ctx->stats.arp_replies++;
        }
    } else if (pkt.has_ipv4 && pkt.has_udp) {
        ctx->stats.udp_datagrams++;
        ctx->stats.udp_payload_bytes += (uint32_t)pkt.udp.payload.len;
    }
    return NS_OK;
}

/* ------------------------------------------------------------------ */
/* Helpers del test: canarios y parsing "a prueba de desbordes"         */
/* ------------------------------------------------------------------ */

#define NS_GUARD         8
#define NS_GUARD_BYTE    0xa5
#define NS_PKT_GUARD_BYTE 0x5a

typedef struct {
    uint8_t pre[NS_GUARD];
    uint8_t data[NS_MAX_FRAME];
    uint8_t post[NS_GUARD];
} ns_guarded_t;

static void ns_guard_init(ns_guarded_t *g)
{
    memset(g, NS_GUARD_BYTE, sizeof(*g));
}

static bool ns_guard_ok(const ns_guarded_t *g)
{
    for (size_t i = 0; i < NS_GUARD; i++) {
        if (g->pre[i] != NS_GUARD_BYTE || g->post[i] != NS_GUARD_BYTE) {
            return false;
        }
    }
    return true;
}

typedef struct {
    uint8_t pre[NS_GUARD];
    ns_packet_t pkt;
    uint8_t post[NS_GUARD];
} ns_pkt_guard_t;

/* Parsea con canarios alrededor de la salida: detecta escrituras de más. */
static ns_err_t ns_parse_pkt_guarded(const uint8_t *data, size_t len)
{
    ns_pkt_guard_t g;
    memset(g.pre, NS_PKT_GUARD_BYTE, sizeof(g.pre));
    memset(g.post, NS_PKT_GUARD_BYTE, sizeof(g.post));

    ns_err_t err = ns_net_parse(data, len, &g.pkt);
    for (size_t i = 0; i < NS_GUARD; i++) {
        test_check(g.pre[i] == NS_PKT_GUARD_BYTE);
        test_check(g.post[i] == NS_PKT_GUARD_BYTE);
    }
    return err;
}

/* ------------------------------------------------------------------ */
/* Test                                                                */
/* ------------------------------------------------------------------ */

static int test_netstack(UNUSED env_t env)
{
    uint8_t frame[NS_MAX_FRAME];
    ns_packet_t pkt;

    /* ---------- 1. byte order y checksum con vectores conocidos ---------- */
    {
        uint8_t be[4] = {0x12, 0x34, 0x56, 0x78};
        uint8_t le16[2] = {0x34, 0x12};
        uint8_t le32[4] = {0x78, 0x56, 0x34, 0x12};
        uint8_t tmp[4];

        test_eq(ns_be16_load(be), 0x1234);
        test_eq(ns_be32_load(be), 0x12345678u);
        test_eq(ns_le16_load(le16), 0x1234);
        test_eq(ns_le32_load(le32), 0x12345678u);

        ns_be16_store(tmp, 0xabcd);
        test_eq(tmp[0], 0xab);
        test_eq(tmp[1], 0xcd);
        ns_le16_store(tmp, 0xabcd);
        test_eq(tmp[0], 0xcd);
        test_eq(tmp[1], 0xab);
        ns_be32_store(tmp, 0xdeadbeef);
        test_eq(tmp[0], 0xde);
        test_eq(tmp[3], 0xef);
        test_eq(ns_bswap16(0x1234), 0x3412);

        /* Vector clásico de RFC 1071: checksum = 0x220d. */
        static const uint8_t vec[8] = {0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7};
        test_eq(ns_csum16(vec, sizeof(vec)), 0x220d);
    }

    /* ---------- 2. ARP request: bytes exactos y parsing ---------- */
    size_t arp_len;
    {
        static const uint8_t expected[NS_ETH_HDR_LEN + NS_ARP_LEN] = {
            /* Ethernet: broadcast, 02:00:00:00:00:01, ethertype ARP */
            0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
            0x02, 0x00, 0x00, 0x00, 0x00, 0x01,
            0x08, 0x06,
            /* ARP: Ethernet/IPv4, hlen 6, plen 4, request */
            0x00, 0x01,
            0x08, 0x00,
            0x06,
            0x04,
            0x00, 0x01,
            /* sha, spa, tha, tpa */
            0x02, 0x00, 0x00, 0x00, 0x00, 0x01,
            0x0a, 0x00, 0x00, 0x01,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x0a, 0x00, 0x00, 0x02,
        };
        ns_guarded_t g;

        ns_guard_init(&g);
        arp_len = ns_arp_frame_build(g.data, sizeof(g.data), NS_ARP_OP_REQUEST,
                                     NS_MAC_BCAST, NS_MAC_A,
                                     NS_MAC_A, NS_IP_A,
                                     NS_MAC_ZERO, NS_IP_B);
        test_eq(arp_len, sizeof(expected));
        test_check(memcmp(g.data, expected, sizeof(expected)) == 0);
        test_check(ns_guard_ok(&g));

        test_eq((int)ns_net_parse(g.data, arp_len, &pkt), (int)NS_OK);
        test_eq(pkt.ethertype, NS_ETHERTYPE_ARP);
        test_check(pkt.has_arp);
        test_check(!pkt.has_ipv4);
        test_eq(pkt.arp.oper, NS_ARP_OP_REQUEST);
        test_eq(pkt.arp.spa, NS_IP_A);
        test_eq(pkt.arp.tpa, NS_IP_B);
        test_check(memcmp(pkt.arp.sha, NS_MAC_A, NS_ETH_ALEN) == 0);
        test_check(memcmp(pkt.arp.tha, NS_MAC_ZERO, NS_ETH_ALEN) == 0);

        /* Cualquier prefijo del frame debe fallar limpiamente. */
        for (size_t len = 0; len < arp_len; len++) {
            test_check(ns_parse_pkt_guarded(g.data, len) != NS_OK);
        }
    }

    /* ---------- 3. IPv4/UDP sintético: campos y checksums ---------- */
    static const uint8_t udp_payload[8] = {0xde, 0xad, 0xbe, 0xef, 0x00, 0x11, 0x22, 0x33};
    size_t udp_len;
    {
        udp_len = ns_udp_frame_build(frame, sizeof(frame), NS_MAC_B, NS_MAC_A,
                                     NS_IP_A, NS_IP_B, 1234, 4321,
                                     udp_payload, sizeof(udp_payload));
        test_eq(udp_len, (size_t)(NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR +
                                  NS_UDP_HDR_LEN + sizeof(udp_payload)));

        test_eq((int)ns_net_parse(frame, udp_len, &pkt), (int)NS_OK);
        test_eq(pkt.ethertype, NS_ETHERTYPE_IPV4);
        test_check(pkt.has_ipv4);
        test_check(pkt.has_udp);
        test_eq(pkt.ip.version, 4);
        test_eq(pkt.ip.ihl, 5);
        test_eq(pkt.ip.total_len, 36);
        test_eq(pkt.ip.id, 0x1234);
        test_eq(pkt.ip.proto, NS_IPPROTO_UDP);
        test_eq(pkt.ip.src, NS_IP_A);
        test_eq(pkt.ip.dst, NS_IP_B);
        test_eq((int)pkt.ip.hdr.len, 20);
        test_check(ns_ipv4_csum_ok(pkt.ip.hdr.data, pkt.ip.hdr.len));
        test_eq(pkt.udp.src_port, 1234);
        test_eq(pkt.udp.dst_port, 4321);
        test_eq(pkt.udp.len, 16);
        test_check(pkt.udp.csum != 0);
        test_check(ns_udp_csum_ok(NS_IP_A, NS_IP_B,
                                 pkt.udp.segment.data, pkt.udp.segment.len));
        test_eq(pkt.udp.payload.len, sizeof(udp_payload));
        test_check(memcmp(pkt.udp.payload.data, udp_payload, sizeof(udp_payload)) == 0);

        /* Cualquier prefijo del frame debe fallar limpiamente. */
        for (size_t len = 0; len < udp_len; len++) {
            test_check(ns_parse_pkt_guarded(frame, len) != NS_OK);
        }
    }

    /* ---------- 4. Errores: truncado, checksum, longitudes, ethertype ---------- */
    {
        uint8_t bad[NS_MAX_FRAME];

        /* Ethernet truncado. */
        test_eq((int)ns_parse_pkt_guarded(frame, 0), (int)NS_ERR_SHORT);
        test_eq((int)ns_parse_pkt_guarded(frame, NS_ETH_HDR_LEN - 1), (int)NS_ERR_SHORT);

        /* Ethertype desconocido (IPv6). */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + 12, 0x86dd);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_ETHERTYPE);

        /* ARP truncado. */
        memcpy(bad, frame, udp_len);
        test_eq((int)ns_parse_pkt_guarded(bad, NS_ETH_HDR_LEN + 4), (int)NS_ERR_SHORT);

        /* ARP con hlen inválido (no es Ethernet/IPv4). */
        test_check(ns_arp_frame_build(bad, sizeof(bad), NS_ARP_OP_REQUEST,
                                      NS_MAC_BCAST, NS_MAC_A, NS_MAC_A, NS_IP_A,
                                      NS_MAC_ZERO, NS_IP_B) == NS_ETH_HDR_LEN + NS_ARP_LEN);
        bad[NS_ETH_HDR_LEN + 4] = 8;
        test_eq((int)ns_parse_pkt_guarded(bad, NS_ETH_HDR_LEN + NS_ARP_LEN), (int)NS_ERR_HDR);

        /* ARP con operación desconocida. */
        test_check(ns_arp_frame_build(bad, sizeof(bad), NS_ARP_OP_REQUEST,
                                      NS_MAC_BCAST, NS_MAC_A, NS_MAC_A, NS_IP_A,
                                      NS_MAC_ZERO, NS_IP_B) == NS_ETH_HDR_LEN + NS_ARP_LEN);
        ns_be16_store(bad + NS_ETH_HDR_LEN + 6, 3);
        test_eq((int)ns_parse_pkt_guarded(bad, NS_ETH_HDR_LEN + NS_ARP_LEN), (int)NS_ERR_PROTO);

        /* IPv4 truncado: total_len (36) > bytes disponibles (35). */
        memcpy(bad, frame, udp_len);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len - 1), (int)NS_ERR_LEN);

        /* ihl < 5. */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN] = 0x44;
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_HDR);

        /* ihl * 4 > bytes disponibles. */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN] = 0x4f; /* ihl 15 => 60 bytes */
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_SHORT);

        /* total_len < hlen, con buffer suficientemente largo. */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN] = 0x46; /* ihl 6 => 24 */
        ns_be16_store(bad + NS_ETH_HDR_LEN + 2, 20);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_LEN);

        /* total_len > buffer. */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + NS_ETH_HDR_LEN + 2, 0xffff);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_LEN);

        /* Checksum IPv4 inválido (se altera el ttl). */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN + 8] ^= 0xff;
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_CSUM);

        /* UDP truncado: total_len = 20 + 4, con checksum IPv4 recalculado. */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + NS_ETH_HDR_LEN + 2, NS_IPV4_MIN_HDR + 4);
        ns_ipv4_csum_update(bad + NS_ETH_HDR_LEN);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_SHORT);

        /* udp_len < cabecera UDP. */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR + 4, 7);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_LEN);

        /* udp_len > payload IPv4. */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR + 4, 17);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_LEN);

        /* Checksum UDP inválido (payload alterado). */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR + NS_UDP_HDR_LEN] ^= 0x01;
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_CSUM);

        /* UDP con checksum 0: en IPv4 significa "sin checksum", se acepta. */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR + 6, 0);
        test_eq((int)ns_net_parse(bad, udp_len, &pkt), (int)NS_OK);
        test_check(pkt.has_udp);

        /* udp_len menor que el payload IPv4 (cola/padding): se acepta. */
        memcpy(bad, frame, udp_len);
        {
            uint8_t *udp = bad + NS_ETH_HDR_LEN + NS_IPV4_MIN_HDR;
            size_t seg = NS_UDP_HDR_LEN + 4;
            ns_be16_store(udp + 4, (uint16_t)seg);
            ns_be16_store(udp + 6, 0);
            ns_be16_store(udp + 6, ns_udp_csum(NS_IP_A, NS_IP_B, udp, seg));
        }
        test_eq((int)ns_net_parse(bad, udp_len, &pkt), (int)NS_OK);
        test_eq((int)pkt.udp.payload.len, 4);

        /* IPv4 con proto distinto de UDP: se parsea la IP pero no hay UDP. */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN + 9] = 1; /* ICMP */
        ns_ipv4_csum_update(bad + NS_ETH_HDR_LEN);
        test_eq((int)ns_net_parse(bad, udp_len, &pkt), (int)NS_OK);
        test_check(pkt.has_ipv4);
        test_check(!pkt.has_udp);

        /* IPv4 fragmentado: no se interpreta como UDP. */
        memcpy(bad, frame, udp_len);
        ns_be16_store(bad + NS_ETH_HDR_LEN + 6, 0x2000); /* MF */
        ns_ipv4_csum_update(bad + NS_ETH_HDR_LEN);
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_PROTO);

        /* Versión distinta de 4. */
        memcpy(bad, frame, udp_len);
        bad[NS_ETH_HDR_LEN] = 0x65;
        test_eq((int)ns_parse_pkt_guarded(bad, udp_len), (int)NS_ERR_HDR);
    }

    /* ---------- 5. Robustez: mutación de cada byte, sin desbordes ---------- */
    {
        uint8_t mut[NS_MAX_FRAME];
        for (size_t i = 0; i < udp_len; i++) {
            memcpy(mut, frame, udp_len);
            mut[i] ^= 0xa5;
            (void)ns_parse_pkt_guarded(mut, udp_len);
        }
        uint8_t arp[NS_MAX_FRAME];
        size_t alen = ns_arp_frame_build(arp, sizeof(arp), NS_ARP_OP_REQUEST,
                                        NS_MAC_BCAST, NS_MAC_A, NS_MAC_A, NS_IP_A,
                                        NS_MAC_ZERO, NS_IP_B);
        for (size_t i = 0; i < alen; i++) {
            memcpy(mut, arp, alen);
            mut[i] ^= 0xa5;
            (void)ns_parse_pkt_guarded(mut, alen);
        }
    }

    /* ---------- 6. Loopback: el stack procesa lo que él mismo emitió ------ */
    {
        ns_wire_t wire;
        ns_ctx_t ctx;
        uint8_t out[NS_MAX_FRAME];
        size_t out_len = 0;
        size_t tx_len;

        ns_wire_init(&wire);
        ns_ctx_init(&ctx, NS_MAC_B, NS_IP_B);

        /* A emite ARP request por el cable. */
        tx_len = ns_arp_frame_build(frame, sizeof(frame), NS_ARP_OP_REQUEST,
                                    NS_MAC_BCAST, NS_MAC_A, NS_MAC_A, NS_IP_A,
                                    NS_MAC_ZERO, NS_IP_B);
        test_eq(tx_len, (size_t)(NS_ETH_HDR_LEN + NS_ARP_LEN));
        test_eq((int)ns_wire_send(&wire, frame, tx_len), (int)NS_OK);
        /* Un segundo frame sin consumir el primero se descarta. */
        test_eq((int)ns_wire_send(&wire, frame, tx_len), (int)NS_ERR_LEN);
        /* Buffer de destino chico: no copia nada y el frame sigue en el cable. */
        test_eq((int)ns_wire_recv(&wire, out, tx_len - 1, &out_len), (int)NS_ERR_LEN);
        test_eq((int)ns_wire_recv(&wire, out, sizeof(out), &out_len), (int)NS_OK);
        test_eq(out_len, tx_len);

        /* B procesa lo que A emitió y genera la respuesta ARP. */
        test_eq((int)ns_stack_rx(&ctx, out, out_len), (int)NS_OK);
        test_eq(ctx.stats.arp_requests, 1u);
        test_eq(ctx.tx_len, (size_t)(NS_ETH_HDR_LEN + NS_ARP_LEN));

        /* La respuesta vuelve por el cable y A valida el echo. */
        test_eq((int)ns_wire_send(&wire, ctx.tx, ctx.tx_len), (int)NS_OK);
        test_eq((int)ns_wire_recv(&wire, out, sizeof(out), &out_len), (int)NS_OK);
        test_eq((int)ns_net_parse(out, out_len, &pkt), (int)NS_OK);
        test_check(pkt.has_arp);
        test_eq(pkt.arp.oper, NS_ARP_OP_REPLY);
        test_eq(pkt.arp.spa, NS_IP_B);
        test_eq(pkt.arp.tpa, NS_IP_A);
        test_check(memcmp(pkt.arp.sha, NS_MAC_B, NS_ETH_ALEN) == 0);
        test_check(memcmp(pkt.arp.tha, NS_MAC_A, NS_ETH_ALEN) == 0);

        /* A emite un datagrama UDP; B lo procesa y cuenta. */
        static const uint8_t ping[5] = {1, 2, 3, 4, 5};
        tx_len = ns_udp_frame_build(frame, sizeof(frame), NS_MAC_B, NS_MAC_A,
                                    NS_IP_A, NS_IP_B, 5555, 7777, ping, sizeof(ping));
        test_check(tx_len != 0);
        test_eq((int)ns_wire_send(&wire, frame, tx_len), (int)NS_OK);
        test_eq((int)ns_wire_recv(&wire, out, sizeof(out), &out_len), (int)NS_OK);
        test_eq((int)ns_stack_rx(&ctx, out, out_len), (int)NS_OK);
        test_eq(ctx.stats.udp_datagrams, 1u);
        test_eq(ctx.stats.udp_payload_bytes, (uint32_t)sizeof(ping));
        test_eq(ctx.tx_len, (size_t)0);

        /* Echo: B responde con el payload invertido, puertos e IPs cambiados. */
        uint8_t pong[sizeof(ping)];
        for (size_t i = 0; i < sizeof(ping); i++) {
            pong[i] = ping[sizeof(ping) - 1 - i];
        }
        tx_len = ns_udp_frame_build(frame, sizeof(frame), NS_MAC_A, NS_MAC_B,
                                    NS_IP_B, NS_IP_A, 7777, 5555, pong, sizeof(pong));
        test_check(tx_len != 0);
        test_eq((int)ns_wire_send(&wire, frame, tx_len), (int)NS_OK);
        test_eq((int)ns_wire_recv(&wire, out, sizeof(out), &out_len), (int)NS_OK);
        test_eq((int)ns_net_parse(out, out_len, &pkt), (int)NS_OK);
        test_check(pkt.has_ipv4);
        test_check(pkt.has_udp);
        test_eq(pkt.ip.src, NS_IP_B);
        test_eq(pkt.ip.dst, NS_IP_A);
        test_eq(pkt.udp.src_port, 7777);
        test_eq(pkt.udp.dst_port, 5555);
        test_eq(pkt.udp.payload.len, sizeof(pong));
        test_check(memcmp(pkt.udp.payload.data, pong, sizeof(pong)) == 0);

        /* Cable vacío: no hay nada que recibir. */
        test_eq((int)ns_wire_recv(&wire, out, sizeof(out), &out_len), (int)NS_ERR_SHORT);
    }

    return (int)sel4test_get_result();
}
DEFINE_TEST(NET0001, "Netstack userspace: Ethernet/ARP/IPv4/UDP con parsing seguro y loopback",
            test_netstack, true)
