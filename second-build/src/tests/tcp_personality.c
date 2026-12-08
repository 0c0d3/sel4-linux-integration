/*
 * TCP-like: listen / accept / send / recv sobre endpoints seL4.
 *
 * seL4 no tiene sockets ni streams: el IPC es "message-based" (un mensaje de
 * hasta seL4_MsgMaxLength palabras por rendezvous). Este módulo emula un canal
 * TCP-like con tres piezas:
 *
 *   listen  : Recv bloqueante sobre un endpoint "de escucha".
 *   accept  : primer mensaje de handshake (MSG_CONNECT). El servidor lo
 *             identifica por el badge que el kernel adjunta al remitente
 *             (una copia badged del cap del endpoint) y responde con
 *             MSG_ACCEPT + un id de conexión (y el badge verificado).
 *   send/recv: dos endpoints por conexión, c2s y s2c, para full-duplex.
 *             El buffer se parte en trozos de <= MAX_CHUNK_WORDS palabras,
 *             cada trozo lleva offset, longitud, checksum parcial y el
 *             checksum total en el último trozo.
 *
 * Además del badge, el "accept" podría devolver un cap: seL4 permite adjuntar
 * caps a un mensaje (seL4_SetCap) y el receptor las copia desde su IPC buffer a
 * su CSpace. Acá se usa el badge/id de sesión para mantener el test simple;
 * ver NOTES.md.
 *
 * Este archivo está pensado para copiarse a
 *   projects/sel4test/apps/sel4test-tests/src/tests/
 * y compilarse dentro de sel4test-tests (CMake hace GLOB de los .c de
 * src/tests).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <string.h>

#include "../helpers.h"

/* ------------------------------------------------------------------ */
/* Protocolo                                                           */
/* ------------------------------------------------------------------ */

enum tcp_msg_label {
    MSG_CONNECT = 1,   /* cliente -> listen : handshake                     */
    MSG_ACCEPT,        /* servidor -> cliente: conexión aceptada            */
    MSG_REFUSE,        /* servidor -> cliente: conexión rechazada           */
    MSG_DATA,          /* trozo intermedio de un stream                    */
    MSG_DATA_END,      /* último trozo (incluye checksum total)             */
    MSG_CLOSE,         /* cliente -> servidor: cierre ordenado              */
    MSG_CLOSE_ACK,     /* servidor -> cliente: cierre confirmado            */
    MSG_ABORT,         /* cliente -> servidor: abortar la conexión         */
    MSG_ERROR,         /* servidor -> cliente: error interno               */
};

enum tcp_refuse_reason {
    REFUSE_BAD_BADGE = 1,
    REFUSE_BAD_REQUEST,
    REFUSE_BAD_PARAM,
};

enum tcp_status {
    TCP_OK = 0,
    TCP_ERR_PARAM = 1,
    TCP_ERR_REFUSED,
    TCP_ERR_PROTO,
    TCP_ERR_CHUNK_CSUM,
    TCP_ERR_TOTAL_CSUM,
    TCP_ERR_LEN,
    TCP_ERR_DATA,
    TCP_ERR_BADGE,
    TCP_ERR_CLOSE,
    TCP_ERR_PEER,
    TCP_ERR_ABORT,
    TCP_ERR_STREAM_MISMATCH,
};

#define SRV_EXPECT_ACCEPTS 2
#define SRV_EXPECT_REFUSED 1

/* Tamaño máximo del buffer que maneja este test (palabras). */
#define MAX_BUF_WORDS 384

/* MR0..MR3 son cabecera; el resto son palabras de payload. */
#define CHUNK_HDR_WORDS 4
#define MAX_CHUNK_WORDS (seL4_MsgMaxLength - CHUNK_HDR_WORDS)

#define CONNECT_WORDS 5

/* Badge de las copias del endpoint de escucha: 0x11, 0x22.
 * El kernel copia el badge del cap usado por el remitente en cada mensaje,
 * así el servidor distingue clientes sin confiar en campos del mensaje. */
#define CLIENT_BADGE(i) ((seL4_Word)(0x11 * ((i) + 1)))

#define TCP_SESSION_BASE 0xc0de0000u

/* ------------------------------------------------------------------ */
/* Checksum e integridad                                               */
/* ------------------------------------------------------------------ */

/* FNV-1a de 32 bits enmascarado a 32 bits: mismo valor en 32 y 64 bits. */
static seL4_Word tcp_csum_word(seL4_Word h, seL4_Word w)
{
    h ^= w;
    h &= 0xffffffffu;
    h *= 16777619u;
    h &= 0xffffffffu;
    return h;
}

#define TCP_CSUM_INIT ((seL4_Word)2166136261u)

static seL4_Word tcp_csum(const seL4_Word *buf, seL4_Word n)
{
    seL4_Word h = TCP_CSUM_INIT;
    for (seL4_Word i = 0; i < n; i++) {
        h = tcp_csum_word(h, buf[i]);
    }
    return h;
}

/* Transformación determinista que aplica el servidor a la respuesta:
 * el cliente puede recalcularla palabra por palabra para verificar. */
static seL4_Word tcp_transform(seL4_Word w, seL4_Word index)
{
    return (w ^ (seL4_Word)0xa5a5a5a5u) + index;
}

static seL4_Word tcp_csum_xform(const seL4_Word *buf, seL4_Word n)
{
    seL4_Word h = TCP_CSUM_INIT;
    for (seL4_Word i = 0; i < n; i++) {
        h = tcp_csum_word(h, tcp_transform(buf[i], i));
    }
    return h;
}

/* Patrón determinista: LCG de 64 bits, truncado al tamaño de palabra. */
static void tcp_fill_pattern(seL4_Word *buf, seL4_Word n, seL4_Word seed)
{
    uint64_t x = (uint64_t)seed * 0x9e3779b97f4a7c15ULL + 1;
    for (seL4_Word i = 0; i < n; i++) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        buf[i] = (seL4_Word)x;
    }
}

/* ------------------------------------------------------------------ */
/* Stream sobre mensajes: partir y reensamblar                          */
/* ------------------------------------------------------------------ */

/*
 * Envía n palabras por ep. Si xform != 0 el servidor aplica tcp_transform.
 * Cada mensaje: MR0=offset, MR1=nwords, MR2=checksum del trozo,
 * MR3=checksum total (sólo en MSG_DATA_END), MR4..=palabras.
 */
static void tcp_send_stream(seL4_CPtr ep, const seL4_Word *buf, seL4_Word n, int xform)
{
    seL4_Word offset = 0;
    seL4_Word total_csum = xform ? tcp_csum_xform(buf, n) : tcp_csum(buf, n);

    while (offset < n) {
        seL4_Word chunk = n - offset;
        if (chunk > MAX_CHUNK_WORDS) {
            chunk = MAX_CHUNK_WORDS;
        }
        seL4_Word last = (offset + chunk == n);
        seL4_Word chunk_csum = TCP_CSUM_INIT;

        seL4_SetMR(0, offset);
        seL4_SetMR(1, chunk);
        for (seL4_Word i = 0; i < chunk; i++) {
            seL4_Word w = xform ? tcp_transform(buf[offset + i], offset + i)
                          : buf[offset + i];
            chunk_csum = tcp_csum_word(chunk_csum, w);
            seL4_SetMR(CHUNK_HDR_WORDS + i, w);
        }
        seL4_SetMR(2, chunk_csum);
        seL4_SetMR(3, last ? total_csum : 0);

        seL4_Send(ep, seL4_MessageInfo_new(last ? MSG_DATA_END : MSG_DATA, 0, 0,
                                           CHUNK_HDR_WORDS + chunk));
        offset += chunk;
    }
}

/*
 * Recibe un stream completo en buf (capacidad cap palabras). Valida
 * offset/longitud, checksum por trozo y checksum total. Devuelve TCP_OK o error.
 */
static int tcp_recv_stream(seL4_CPtr ep, seL4_Word *buf, seL4_Word cap,
                           seL4_Word *out_total, seL4_Word *out_csum)
{
    seL4_Word offset = 0;
    seL4_Word whole_csum = TCP_CSUM_INIT;

    for (;;) {
        seL4_Word badge = 0;
        seL4_MessageInfo_t info = seL4_Recv(ep, &badge);
        seL4_Word label = seL4_MessageInfo_get_label(info);
        seL4_Word len = seL4_MessageInfo_get_length(info);

        if (label == MSG_ERROR) {
            return TCP_ERR_PEER;
        }
        if (label == MSG_ABORT) {
            return TCP_ERR_ABORT;
        }
        if ((label != MSG_DATA && label != MSG_DATA_END) ||
            len < CHUNK_HDR_WORDS || len > seL4_MsgMaxLength) {
            return TCP_ERR_PROTO;
        }

        seL4_Word off = seL4_GetMR(0);
        seL4_Word n = seL4_GetMR(1);
        if (n == 0 || n != len - CHUNK_HDR_WORDS || off != offset ||
            off > cap || n > cap - off) {
            return TCP_ERR_PROTO;
        }

        seL4_Word chunk_csum = TCP_CSUM_INIT;
        for (seL4_Word i = 0; i < n; i++) {
            seL4_Word w = seL4_GetMR(CHUNK_HDR_WORDS + i);
            buf[off + i] = w;
            chunk_csum = tcp_csum_word(chunk_csum, w);
            whole_csum = tcp_csum_word(whole_csum, w);
        }
        if (chunk_csum != seL4_GetMR(2)) {
            return TCP_ERR_CHUNK_CSUM;
        }
        offset += n;

        if (label == MSG_DATA_END) {
            if (whole_csum != seL4_GetMR(3)) {
                return TCP_ERR_TOTAL_CSUM;
            }
            *out_total = offset;
            *out_csum = whole_csum;
            return TCP_OK;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Servidor: listen + accept + servicio de una conexión                 */
/* ------------------------------------------------------------------ */

typedef struct {
    seL4_CPtr listen_ep;
    volatile seL4_Word accepted;
    volatile seL4_Word refused;
    volatile seL4_Word served_ok;
    volatile seL4_Word errors;
} tcp_server_t;

static int tcp_serve_connection(seL4_CPtr c2s, seL4_CPtr s2c,
                                seL4_Word expect_words, seL4_Word expect_csum)
{
    seL4_Word rx[MAX_BUF_WORDS];
    seL4_Word total = 0;
    seL4_Word csum = 0;

    int err = tcp_recv_stream(c2s, rx, MAX_BUF_WORDS, &total, &csum);
    if (err != TCP_OK) {
        seL4_SetMR(0, err);
        seL4_Send(s2c, seL4_MessageInfo_new(MSG_ERROR, 0, 0, 1));
        return err;
    }
    if (total != expect_words || csum != expect_csum) {
        seL4_SetMR(0, TCP_ERR_STREAM_MISMATCH);
        seL4_Send(s2c, seL4_MessageInfo_new(MSG_ERROR, 0, 0, 1));
        return TCP_ERR_STREAM_MISMATCH;
    }

    /* Respuesta bidireccional: el servidor transforma el buffer y lo envía. */
    tcp_send_stream(s2c, rx, total, 1);

    /* Cierre ordenado. Si el cliente abortó, no mandamos ACK (quedaría
     * encolado y lo recibiría la conexión siguiente). */
    seL4_Word badge = 0;
    seL4_MessageInfo_t info = seL4_Recv(c2s, &badge);
    seL4_Word label = seL4_MessageInfo_get_label(info);
    if (label == MSG_ABORT) {
        return TCP_ERR_ABORT;
    }
    if (label != MSG_CLOSE) {
        return TCP_ERR_CLOSE;
    }
    seL4_Send(s2c, seL4_MessageInfo_new(MSG_CLOSE_ACK, 0, 0, 0));
    return TCP_OK;
}

/*
 * Hilo servidor. "listen" = Recv sobre listen_ep. Cada mensaje que llega es
 * un intento de conexión; el badge identifica al cliente. "accept" = validar
 * el handshake y contestar con MSG_ACCEPT (id de conexión + badge).
 */
static int tcp_server_main(seL4_Word arg0, UNUSED seL4_Word arg1, UNUSED seL4_Word arg2,
                           UNUSED seL4_Word arg3)
{
    tcp_server_t *srv = (tcp_server_t *)arg0;
    int rc = TCP_OK;

    while (srv->accepted < SRV_EXPECT_ACCEPTS) {
        seL4_Word badge = 0;
        seL4_MessageInfo_t info = seL4_Recv(srv->listen_ep, &badge);

        if (seL4_MessageInfo_get_label(info) != MSG_CONNECT ||
            seL4_MessageInfo_get_length(info) < CONNECT_WORDS) {
            seL4_SetMR(0, REFUSE_BAD_REQUEST);
            seL4_Reply(seL4_MessageInfo_new(MSG_REFUSE, 0, 0, 1));
            srv->refused++;
            continue;
        }

        seL4_Word session = seL4_GetMR(0);
        seL4_CPtr c2s = (seL4_CPtr)seL4_GetMR(1);
        seL4_CPtr s2c = (seL4_CPtr)seL4_GetMR(2);
        seL4_Word nwords = seL4_GetMR(3);
        seL4_Word csum = seL4_GetMR(4);
        seL4_Word want_badge = CLIENT_BADGE(srv->accepted);

        /* El badge lo puso el kernel según el cap usado; no es falsificable
         * por el cliente. Un cap sin badge llega como 0. */
        if (badge != want_badge) {
            seL4_SetMR(0, REFUSE_BAD_BADGE);
            seL4_SetMR(1, badge);
            seL4_Reply(seL4_MessageInfo_new(MSG_REFUSE, 0, 0, 2));
            srv->refused++;
            continue;
        }
        if (session == 0 || nwords == 0 || nwords > MAX_BUF_WORDS) {
            seL4_SetMR(0, REFUSE_BAD_PARAM);
            seL4_Reply(seL4_MessageInfo_new(MSG_REFUSE, 0, 0, 1));
            srv->refused++;
            continue;
        }

        /* accept(): id de conexión + identidad verificada + tamaño de trozo. */
        seL4_SetMR(0, srv->accepted);
        seL4_SetMR(1, badge);
        seL4_SetMR(2, MAX_CHUNK_WORDS);
        seL4_Reply(seL4_MessageInfo_new(MSG_ACCEPT, 0, 0, 3));

        rc = tcp_serve_connection(c2s, s2c, nwords, csum);
        if (rc != TCP_OK) {
            srv->errors++;
            break; /* no volver a bloquearse en listen tras un error */
        }
        srv->served_ok++;
        srv->accepted++;
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* Cliente                                                             */
/* ------------------------------------------------------------------ */

static seL4_MessageInfo_t tcp_connect(seL4_CPtr listen_cap, seL4_Word session,
                                     seL4_CPtr c2s, seL4_CPtr s2c,
                                     seL4_Word nwords, seL4_Word csum)
{
    seL4_SetMR(0, session);
    seL4_SetMR(1, (seL4_Word)c2s);
    seL4_SetMR(2, (seL4_Word)s2c);
    seL4_SetMR(3, nwords);
    seL4_SetMR(4, csum);
    return seL4_Call(listen_cap, seL4_MessageInfo_new(MSG_CONNECT, 0, 0, CONNECT_WORDS));
}

/* Intento de conexión con un cap sin badge: accept debe rechazarlo. */
static int tcp_run_refused(env_t env, seL4_CPtr listen_cap)
{
    seL4_CPtr c2s = vka_alloc_endpoint_leaky(&env->vka);
    seL4_CPtr s2c = vka_alloc_endpoint_leaky(&env->vka);

    seL4_MessageInfo_t info = tcp_connect(listen_cap, TCP_SESSION_BASE, c2s, s2c, 4, 0);
    if (seL4_MessageInfo_get_label(info) != MSG_REFUSE ||
        seL4_MessageInfo_get_length(info) < 2) {
        return TCP_ERR_PROTO;
    }
    if (seL4_GetMR(0) != REFUSE_BAD_BADGE) {
        return TCP_ERR_PROTO;
    }
    if (seL4_GetMR(1) != 0) { /* cap sin badge => badge 0 */
        return TCP_ERR_BADGE;
    }
    return TCP_OK;
}

/* Conexión completa: connect, subida, bajada verificada y cierre. */
static int tcp_run_connection(env_t env, seL4_CPtr listen_cap,
                              seL4_Word expect_badge, seL4_Word nwords,
                              seL4_Word seed)
{
    seL4_CPtr c2s = vka_alloc_endpoint_leaky(&env->vka);
    seL4_CPtr s2c = vka_alloc_endpoint_leaky(&env->vka);
    seL4_Word tx[MAX_BUF_WORDS];
    seL4_Word rx[MAX_BUF_WORDS];
    seL4_Word badge = 0;

    if (nwords == 0 || nwords > MAX_BUF_WORDS) {
        return TCP_ERR_PARAM;
    }
    tcp_fill_pattern(tx, nwords, seed);

    seL4_MessageInfo_t info = tcp_connect(listen_cap, TCP_SESSION_BASE + expect_badge,
                                         c2s, s2c, nwords, tcp_csum(tx, nwords));

    if (seL4_MessageInfo_get_label(info) != MSG_ACCEPT) {
        seL4_Send(c2s, seL4_MessageInfo_new(MSG_ABORT, 0, 0, 0));
        return TCP_ERR_REFUSED;
    }
    if (seL4_MessageInfo_get_length(info) < 3) {
        seL4_Send(c2s, seL4_MessageInfo_new(MSG_ABORT, 0, 0, 0));
        return TCP_ERR_PROTO;
    }
    /* accept devolvió el badge que el kernel adjuntó al CONNECT. */
    if (seL4_GetMR(1) != expect_badge) {
        seL4_Send(c2s, seL4_MessageInfo_new(MSG_ABORT, 0, 0, 0));
        return TCP_ERR_BADGE;
    }

    /* Subida: cliente -> servidor. */
    tcp_send_stream(c2s, tx, nwords, 0);

    /* Bajada: servidor -> cliente, con transformación verificable. */
    seL4_Word total = 0;
    seL4_Word csum = 0;
    int rc = tcp_recv_stream(s2c, rx, MAX_BUF_WORDS, &total, &csum);
    if (rc != TCP_OK) {
        return rc;
    }
    if (total != nwords) {
        return TCP_ERR_LEN;
    }
    if (csum != tcp_csum_xform(tx, nwords)) {
        return TCP_ERR_TOTAL_CSUM;
    }
    for (seL4_Word i = 0; i < nwords; i++) {
        if (rx[i] != tcp_transform(tx[i], i)) {
            return TCP_ERR_DATA;
        }
    }

    /* Cierre ordenado. */
    seL4_Send(c2s, seL4_MessageInfo_new(MSG_CLOSE, 0, 0, 0));
    info = seL4_Recv(s2c, &badge);
    if (seL4_MessageInfo_get_label(info) != MSG_CLOSE_ACK) {
        return TCP_ERR_CLOSE;
    }
    return TCP_OK;
}

/* ------------------------------------------------------------------ */
/* Test                                                                */
/* ------------------------------------------------------------------ */

static int test_tcp_like(env_t env)
{
    tcp_server_t srv;
    helper_thread_t thread;
    cspacepath_t listen_path;
    cspacepath_t badged[2];

    memset(&srv, 0, sizeof(srv));

    /* "listen socket": endpoint de escucha. */
    seL4_CPtr listen = vka_alloc_endpoint_leaky(&env->vka);
    srv.listen_ep = listen;

    /* Copias badged: el kernel estampa el badge del remitente en el mensaje. */
    vka_cspace_make_path(&env->vka, listen, &listen_path);
    for (int i = 0; i < 2; i++) {
        test_eq(vka_cspace_alloc_path(&env->vka, &badged[i]), 0);
        test_eq(vka_cnode_mint(&badged[i], &listen_path, seL4_AllRights,
                               CLIENT_BADGE(i)), 0);
    }

    /* Servidor en un hilo helper del mismo VSpace/CSpace. */
    create_helper_thread(env, &thread);
    start_helper(env, &thread, tcp_server_main, (seL4_Word)&srv, 0, 0, 0);
    set_helper_priority(env, &thread, env->priority);

    int rc = TCP_OK;
    /* 1) cap sin badge: accept rechaza (badge 0), no hay conexión. */
    rc = tcp_run_refused(env, listen);
    /* 2) conexión badged #1: 300 palabras => 3 trozos (116+116+68). */
    if (rc == TCP_OK) {
        rc = tcp_run_connection(env, badged[0].capPtr, CLIENT_BADGE(0), 300, 0xa5);
    }
    /* 3) conexión badged #2: 7 palabras => un solo trozo (MSG_DATA_END). */
    if (rc == TCP_OK) {
        rc = tcp_run_connection(env, badged[1].capPtr, CLIENT_BADGE(1), 7, 0x5a);
    }

    int helper_rc = -1;
    if (rc == TCP_OK) {
        helper_rc = wait_for_helper(&thread);
    }
    cleanup_helper(env, &thread);

    test_eq(rc, TCP_OK);
    test_eq(helper_rc, TCP_OK);
    test_eq(srv.refused, (seL4_Word)SRV_EXPECT_REFUSED);
    test_eq(srv.accepted, (seL4_Word)SRV_EXPECT_ACCEPTS);
    test_eq(srv.served_ok, (seL4_Word)SRV_EXPECT_ACCEPTS);
    test_eq(srv.errors, (seL4_Word)0);
    return sel4test_get_result();
}
DEFINE_TEST(TCP0001, "TCP-like: listen/accept por badge + stream bidireccional con checksum",
            test_tcp_like, true)
