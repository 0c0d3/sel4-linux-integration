/*
 * Copyright 2026
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Minimal DMA manager + bounce buffer test for seL4 userspace (x86_64).
 *
 * ============================================================================
 * CONTEXTO DE SEGURIDAD: SIN IOMMU
 * ============================================================================
 * En esta configuracion CONFIG_IOMMU esta deshabilitado. Sin IOMMU (VT-d/SMMU)
 * el dispositivo DMA ve y puede escribir en el espacio de direcciones FISICAS
 * COMPLETO: no hay traduccion ni permisos por dispositivo. Un dispositivo
 * comprometido o con un descriptor corrupto puede leer/escribir cualquier
 * direccion fisica, incluida la memoria del kernel, de otros procesos o de
 * este mismo proceso.
 *
 * Las mitigaciones que se implementan aca son SOLO de software y NO son
 * aislamiento real:
 *   1. bounce buffer: el dispositivo nunca DMA-ea directo sobre buffers del
 *      cliente; solo sobre una region propia, alineada y acotada, y el CPU
 *      copia de ida y vuelta validando tamanos.
 *   2. validacion de rangos: se verifica que cualquier (paddr, size) que se
 *      use pertenezca exactamente a una region registrada del DMA manager,
 *      que no haya overflow aritmetico y que el tamano sea > 0.
 * Con IOMMU el dispositivo veria solo direcciones I/O virtuales mapeadas
 * (ver libsel4utils/src/iommu_dma.c:170-173, donde dma_pin() devuelve el
 * vaddr porque el IOMMU traduce).
 *
 * ============================================================================
 * DE DONDE SALE LA DIRECCION FISICA (paddr)
 * ============================================================================
 * El "dma_manager" de libethdrivers es en realidad un ps_dma_man_t
 * (util_libs/libplatsupport/include/platsupport/io.h:238-245), inicializado
 * por sel4utils_new_page_dma_alloc()
 * (seL4_libs/libsel4utils/src/page_dma.c:186-201) o, con IOMMU, por
 * sel4utils_make_iommu_dma_alloc()
 * (seL4_libs/libsel4utils/src/iommu_dma.c:190-205).
 *
 * La cadena concreta es:
 *   - dma_alloc_pin() (util_libs/libethdrivers/src/helpers.c:10-36) hace
 *     ps_dma_alloc() + ps_dma_pin().
 *   - En page_dma.c el alloc es un untyped del VKA:
 *       vka_alloc_untyped()                      page_dma.c:83
 *       paddr = vka_utspace_paddr(...)            page_dma.c:89
 *     y el paddr se guarda en la metadata dma_alloc_t.
 *   - La metadata se publica en el vspace como "cookie" al mapear:
 *       vspace_map_pages_at_vaddr(..., (uintptr_t *)&alloc, ...)
 *                                                page_dma.c:126
 *     (vspace: sel4utils_map_pages_at_vaddr ... update_entries con cookie,
 *      libsel4utils/src/vspace/vspace.c:282-298 y :338-361).
 *   - dma_pin() recupera la metadata con vspace_get_cookie()
 *     (page_dma.c:49-58; vspace_get_cookie en
 *     libsel4utils/src/vspace/vspace.c:442-446) y devuelve
 *     alloc->paddr + (addr - alloc->base).
 *
 * O sea: no se obtiene el paddr desde el frame cap, sino desde el untyped del
 * que se retiparon los frames. Los untyped estan alineados a su tamano y son
 * fisicamente contiguos, asi que el frame i tiene paddr = untyped_paddr +
 * i * 4096. El paddr de un objeto VKA tambien se puede pedir con
 * vka_object_paddr() (libsel4vka/include/vka/object.h:119-122).
 *
 * En x86 ademas existe una via directa cap->paddr:
 * seL4_X86_Page_GetAddress (kernel/src/arch/x86/kernel/vspace.c:1098-1104,
 * performPageGetAddress en :18-35). Es solo de consulta, no permite asignar
 * memoria en un paddr elegido.
 *
 * IMPORTANTE (encontrado en este arbol): el proceso de tests de seL4test
 * registra los untypeds en allocman SIN paddr:
 *   allocman_utspace_add_uts(allocator, 1, &path, &size_bits, NULL, ...)
 *   projects/sel4test/apps/sel4test-tests/src/main.c:103-116
 * ("allocman doesn't require the paddr unless we need to ask for phys
 * addresses, which we don't"). Por eso alli vka_utspace_paddr() devuelve
 * VKA_NO_PADDR (= ALLOCMAN_NO_PADDR = 1): vka.h:112 y
 * libsel4allocman/include/allocman/utspace/utspace.h:39.
 *
 * Por eso este test usa dos mecanismos:
 *   A. primario: vka_utspace_paddr() sobre el untyped (page_dma.c:89).
 *   B. fallback: si A no esta disponible, se retipan los frames y se consulta
 *      el paddr real de cada uno con seL4_ARCH_Page_GetAddress; se verifica
 *      que sean contiguos (frame i == base + i*4K) y se usa base.
 * Sin ninguno de los dos no hay DMA seguro posible. Otra alternativa (no
 * usada aca) es mapear un frame de un untyped de paddr conocido de antemano
 * (vka_alloc_untyped_at()/vka_alloc_object_at(), object.h:83-91 y :130-134),
 * por ejemplo un untyped de dispositivo cuya direccion provee la plataforma.
 */

#include <autoconf.h>
#include <sel4/sel4.h>
#include <sel4test/test.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <vka/vka.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <vka/kobject_t.h>
#include <vspace/vspace.h>
#include <utils/util.h>

/*
 * Politica de este manager minimo:
 *  - hasta 4 regiones simultaneas,
 *  - cada region de hasta 16 paginas de 4K (64 KiB),
 *  - alineacion soportada: <= 4K (la pagina siempre es 4K).
 * Estos limites son deliberados y permiten probar los casos de error.
 */
#define DMA_MAX_ALLOCS      (4)
#define DMA_MAX_PAGES       (16)
#define DMA_MAX_ALLOC_BYTES (DMA_MAX_PAGES * PAGE_SIZE_4K)
#define BOUNCE_SIZE         (2 * PAGE_SIZE_4K)

/* ------------------------------------------------------------------------- */
/* Tipos                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct dma_buf {
    void *vaddr;        /* direccion virtual del CPU (mapeada uncached)      */
    uintptr_t paddr;    /* direccion fisica que ve el dispositivo            */
    size_t size;        /* bytes utiles (multiplo de 4K)                      */
} dma_buf_t;

#define DMA_BUF_NULL ((dma_buf_t) { .vaddr = NULL, .paddr = 0, .size = 0 })

typedef struct dma_alloc {
    bool used;
    void *vaddr;
    uintptr_t paddr;
    size_t size;
    size_t size_bits;
    size_t num_pages;
    vka_object_t ut;
    seL4_CPtr frames[DMA_MAX_PAGES];
} dma_alloc_t;

typedef struct dma_manager {
    vka_t *vka;
    vspace_t *vspace;
    dma_alloc_t allocs[DMA_MAX_ALLOCS];
    /* Cuantas regiones usaron el fallback Page_GetAddress (sin paddr VKA) */
    unsigned int paddr_fallback_count;
} dma_manager_t;

typedef struct bounce_buffer {
    dma_manager_t *dma;
    dma_buf_t dma_buf;
    size_t capacity;
    bool ready;
} bounce_buffer_t;

/* ------------------------------------------------------------------------- */
/* DMA manager minimo: alloc(size) -> {vaddr, paddr}, free                    */
/* ------------------------------------------------------------------------- */

static int dma_manager_init(dma_manager_t *dma, vka_t *vka, vspace_t *vspace)
{
    if (dma == NULL || vka == NULL || vspace == NULL) {
        return -1;
    }
    memset(dma, 0, sizeof(*dma));
    dma->vka = vka;
    dma->vspace = vspace;
    return 0;
}

static dma_alloc_t *dma_find_free(dma_manager_t *dma)
{
    for (int i = 0; i < DMA_MAX_ALLOCS; i++) {
        if (!dma->allocs[i].used) {
            return &dma->allocs[i];
        }
    }
    return NULL;
}

static dma_alloc_t *dma_lookup(dma_manager_t *dma, const void *vaddr)
{
    if (vaddr == NULL) {
        return NULL;
    }
    for (int i = 0; i < DMA_MAX_ALLOCS; i++) {
        if (dma->allocs[i].vaddr == vaddr) {
            return &dma->allocs[i];
        }
    }
    return NULL;
}

/*
 * Validacion de rango: (paddr, size) debe caer COMPLETAMENTE dentro de una
 * region registrada y no debe desbordar. Es la unica barrera de software que
 * tenemos sin IOMMU: el hardware no valida nada.
 */
static bool dma_range_is_valid(dma_manager_t *dma, uintptr_t paddr, size_t size)
{
    if (size == 0) {
        return false;
    }
    /* paddr + size no debe desbordar uintptr_t */
    if (paddr > UINTPTR_MAX - size) {
        return false;
    }
    for (int i = 0; i < DMA_MAX_ALLOCS; i++) {
        dma_alloc_t *a = &dma->allocs[i];
        if (!a->used) {
            continue;
        }
        if (paddr >= a->paddr && paddr + size <= a->paddr + a->size) {
            return true;
        }
    }
    return false;
}

static void dma_unmap_pages(dma_manager_t *dma, dma_alloc_t *a, size_t num_pages)
{
    for (size_t i = 0; i < num_pages; i++) {
        vspace_unmap_pages(dma->vspace, (uint8_t *) a->vaddr + i * PAGE_SIZE_4K,
                           1, PAGE_BITS_4K, NULL);
    }
}

static void dma_delete_frame_caps(dma_manager_t *dma, dma_alloc_t *a, size_t num_frames)
{
    for (size_t i = 0; i < num_frames; i++) {
        if (a->frames[i] == 0) {
            continue;
        }
        cspacepath_t path;
        vka_cspace_make_path(dma->vka, a->frames[i], &path);
        vka_cnode_delete(&path);
        vka_cspace_free(dma->vka, a->frames[i]);
        a->frames[i] = 0;
    }
}

static dma_buf_t dma_alloc(dma_manager_t *dma, size_t size, size_t alignment)
{
    dma_alloc_t *a = NULL;
    reservation_t res = { .res = NULL };
    void *vaddr = NULL;
    size_t mapped_pages = 0;
    size_t retyped_frames = 0;

    /*
     * Sin IOMMU el rango fisico es la unica frontera: validar entradas antes
     * de tocar el allocator. alignment == 0 se interpreta como "4K".
     */
    if (dma == NULL || size == 0 || size > DMA_MAX_ALLOC_BYTES) {
        ZF_LOGE("dma_alloc: tamano invalido: %zu (max %zu)", size, (size_t) DMA_MAX_ALLOC_BYTES);
        return DMA_BUF_NULL;
    }
    if (alignment != 0 && (!IS_POWER_OF_2(alignment) || alignment > PAGE_SIZE_4K)) {
        ZF_LOGE("dma_alloc: alineacion no soportada: %zu (solo potencias de 2 <= 4K)",
                alignment);
        return DMA_BUF_NULL;
    }

    a = dma_find_free(dma);
    if (a == NULL) {
        ZF_LOGE("dma_alloc: sin slots libres");
        return DMA_BUF_NULL;
    }
    memset(a, 0, sizeof(*a));

    /* Redondear a pagina y luego a potencia de 2 (los untyped son potencias de 2) */
    size_t rounded = ROUND_UP(size, PAGE_SIZE_4K);
    size_t size_bits = LOG_BASE_2(rounded);
    if (BIT(size_bits) != rounded) {
        size_bits++;
    }
    rounded = BIT(size_bits);

    /* Un untyped fisicamente contiguo es lo que garantiza DMA contiguo */
    int error = vka_alloc_untyped(dma->vka, (uint32_t) size_bits, &a->ut);
    if (error) {
        ZF_LOGE("dma_alloc: vka_alloc_untyped(%zu bits) fallo: %d", size_bits, error);
        goto error;
    }

    /*
     * MECANISMO paddr primario: page_dma.c:89. El untyped es contiguo y esta
     * alineado a su tamano, asi que los frames retipados secuencialmente
     * quedan en paddr + i * 4K. Puede devolver VKA_NO_PADDR si el allocator
     * no fue inicializado con paddr (caso de sel4test-tests, main.c:103-116).
     */
    a->paddr = vka_utspace_paddr(dma->vka, a->ut.ut, seL4_UntypedObject, size_bits);

    a->num_pages = rounded / PAGE_SIZE_4K;
    a->size = rounded;
    a->size_bits = size_bits;

    /*
     * Reservar en el vspace con cacheable = 0: sel4utils mapea con
     * seL4_ARCH_Uncached_VMAttributes (libsel4utils/src/mapping.c:31-32).
     * En x86 eso es seL4_X86_CacheDisabled (vspace/arch/page.h:37).
     */
    res = vspace_reserve_range(dma->vspace, rounded, seL4_AllRights, 0, &vaddr);
    if (!res.res) {
        ZF_LOGE("dma_alloc: vspace_reserve_range fallo");
        goto error;
    }
    a->vaddr = vaddr;

    /* Crear los frames retipando del untyped (contiguos) */
    for (size_t i = 0; i < a->num_pages; i++) {
        cspacepath_t path;
        error = vka_cspace_alloc_path(dma->vka, &path);
        if (error) {
            ZF_LOGE("dma_alloc: vka_cspace_alloc_path fallo: %d", error);
            goto error;
        }
        a->frames[i] = path.capPtr;
        seL4_Error serr = seL4_Untyped_Retype(a->ut.cptr,
                                             kobject_get_type(KOBJECT_FRAME, PAGE_BITS_4K),
                                             PAGE_BITS_4K, path.root, path.dest,
                                             path.destDepth, path.offset, 1);
        if (serr != seL4_NoError) {
            ZF_LOGE("dma_alloc: seL4_Untyped_Retype fallo: %d", serr);
            a->frames[i] = 0;
            vka_cspace_free(dma->vka, path.capPtr);
            goto error;
        }
        retyped_frames++;
    }

    /*
     * Fallback paddr: sin paddr en el allocator se consulta el paddr real de
     * cada frame con el kernel (x86 Page_GetAddress) y se exige contiguridad.
     * Se hace antes de mapear: GetAddress solo necesita el frame cap.
     */
    if (a->paddr == VKA_NO_PADDR) {
        uintptr_t base = 0;
        ZF_LOGW("dma_alloc: VKA_NO_PADDR; usando fallback seL4_ARCH_Page_GetAddress");
        for (size_t i = 0; i < a->num_pages; i++) {
            seL4_ARCH_Page_GetAddress_t got = seL4_ARCH_Page_GetAddress(a->frames[i]);
            if (got.error != seL4_NoError) {
                ZF_LOGE("dma_alloc: Page_GetAddress fallo: %d", got.error);
                goto error;
            }
            if (i == 0) {
                base = (uintptr_t) got.paddr;
            } else if ((uintptr_t) got.paddr != base + i * PAGE_SIZE_4K) {
                ZF_LOGE("dma_alloc: frames no contiguos: %p != %p",
                        (void *) (uintptr_t) got.paddr,
                        (void *) (base + i * PAGE_SIZE_4K));
                goto error;
            }
        }
        if (base == 0) {
            ZF_LOGE("dma_alloc: paddr base 0 invalido");
            goto error;
        }
        a->paddr = base;
        dma->paddr_fallback_count++;
    }

    /*
     * Mapear cada frame. La cookie apunta a la metadata de la region y se
     * recupera luego con vspace_get_cookie() (page_dma.c:49-58).
     */
    for (size_t i = 0; i < a->num_pages; i++) {
        uintptr_t cookie = (uintptr_t) a;
        error = vspace_map_pages_at_vaddr(dma->vspace, &a->frames[i], &cookie,
                                          (uint8_t *) a->vaddr + i * PAGE_SIZE_4K,
                                          1, PAGE_BITS_4K, res);
        if (error) {
            ZF_LOGE("dma_alloc: vspace_map_pages_at_vaddr fallo: %d", error);
            goto error;
        }
        mapped_pages++;
    }

    /* La reserva ya no se necesita: las entradas mapeadas quedan intactas */
    vspace_free_reservation(dma->vspace, res);
    res.res = NULL;

    a->used = true;
    ZF_LOGI("dma_alloc: vaddr=%p paddr=%p size=%zu", a->vaddr, (void *) a->paddr, a->size);
    return (dma_buf_t) { .vaddr = a->vaddr, .paddr = a->paddr, .size = a->size };

error:
    if (a != NULL) {
        /*
         * Desmapear MIENTRAS la reserva sigue viva: vspace_unmap_pages vuelve
         * a marcar las entradas como RESERVED y luego la reserva se libera
         * limpiamente (si no, quedarian paginas reservadas para siempre).
         */
        dma_unmap_pages(dma, a, mapped_pages);
        if (res.res) {
            vspace_free_reservation(dma->vspace, res);
        }
        dma_delete_frame_caps(dma, a, retyped_frames);
        if (a->ut.cptr) {
            vka_free_object(dma->vka, &a->ut);
        }
        memset(a, 0, sizeof(*a));
    }
    return DMA_BUF_NULL;
}

static int dma_free(dma_manager_t *dma, dma_buf_t *buf)
{
    if (dma == NULL || buf == NULL || buf->vaddr == NULL) {
        ZF_LOGE("dma_free: argumento invalido");
        return -1;
    }

    dma_alloc_t *a = dma_lookup(dma, buf->vaddr);
    if (a == NULL) {
        ZF_LOGE("dma_free: %p no pertenece a este manager", buf->vaddr);
        return -1;
    }
    if (!a->used) {
        ZF_LOGE("dma_free: doble free de %p detectado", buf->vaddr);
        return -1;
    }

    /* Reserva ya liberada -> vspace_unmap_pages limpia las entradas */
    dma_unmap_pages(dma, a, a->num_pages);
    dma_delete_frame_caps(dma, a, a->num_pages);
    vka_free_object(dma->vka, &a->ut);

    /*
     * Mantener vaddr/paddr en la entrada y NO tocar buf: asi un segundo free
     * del mismo buffer se detecta como doble free. Cuidado: si el slot se
     * reutiliza para otra region con el mismo vaddr, un free obsoleto podria
     * liberar la region nueva; el cliente no debe reusar buffers ya liberados.
     */
    a->used = false;
    a->size = 0;
    a->num_pages = 0;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Bounce buffer                                                             */
/* ------------------------------------------------------------------------- */

/*
 * Sin IOMMU el dispositivo DMA-ea sobre el buffer del bounce (nuestra region)
 * y nunca sobre el buffer del cliente. El CPU copia y valida:
 *   cliente -> bounce -> dispositivo -> bounce -> cliente
 * En x86 la memoria "uncached" no requiere mantenimiento de cache. Si el
 * mapeo fuera cached habria que limpiar/invalidar alrededor de las copias
 * (ver dma_cache_op en page_dma.c:160-184).
 */
static int bounce_init(bounce_buffer_t *bounce, dma_manager_t *dma, size_t size)
{
    if (bounce == NULL || dma == NULL || size == 0) {
        return -1;
    }
    memset(bounce, 0, sizeof(*bounce));
    bounce->dma = dma;
    bounce->dma_buf = dma_alloc(dma, size, PAGE_SIZE_4K);
    if (bounce->dma_buf.vaddr == NULL) {
        return -1;
    }
    bounce->capacity = bounce->dma_buf.size;
    bounce->ready = true;
    return 0;
}

static int bounce_copy_to_dma(bounce_buffer_t *bounce, const void *src, size_t size)
{
    if (bounce == NULL || !bounce->ready || src == NULL ||
        size == 0 || size > bounce->capacity) {
        return -1;
    }
    if (!dma_range_is_valid(bounce->dma, bounce->dma_buf.paddr, size)) {
        return -1;
    }
    memcpy(bounce->dma_buf.vaddr, src, size);
    return 0;
}

static int bounce_copy_from_dma(bounce_buffer_t *bounce, void *dst, size_t size)
{
    if (bounce == NULL || !bounce->ready || dst == NULL ||
        size == 0 || size > bounce->capacity) {
        return -1;
    }
    if (!dma_range_is_valid(bounce->dma, bounce->dma_buf.paddr, size)) {
        return -1;
    }
    memcpy(dst, bounce->dma_buf.vaddr, size);
    return 0;
}

static int bounce_destroy(bounce_buffer_t *bounce)
{
    if (bounce == NULL || !bounce->ready) {
        return -1;
    }
    int error = dma_free(bounce->dma, &bounce->dma_buf);
    bounce->ready = false;
    bounce->capacity = 0;
    return error;
}

/* ------------------------------------------------------------------------- */
/* Helpers de test                                                           */
/* ------------------------------------------------------------------------- */

static bool dma_bufs_overlap(const dma_buf_t *a, const dma_buf_t *b)
{
    return (uintptr_t) a->vaddr < (uintptr_t) b->vaddr + b->size &&
           (uintptr_t) b->vaddr < (uintptr_t) a->vaddr + a->size;
}

static bool dma_paddrs_overlap(const dma_buf_t *a, const dma_buf_t *b)
{
    return a->paddr < b->paddr + b->size && b->paddr < a->paddr + a->size;
}

static int dma_test_pattern(dma_buf_t *buf)
{
    volatile uint8_t *bytes = buf->vaddr;
    for (size_t i = 0; i < buf->size; i++) {
        bytes[i] = (uint8_t) (i * 7u + 3u);
    }
    for (size_t i = 0; i < buf->size; i++) {
        if (bytes[i] != (uint8_t) (i * 7u + 3u)) {
            ZF_LOGE("patron byte distinto en offset %zu", i);
            return -1;
        }
    }

    volatile uint32_t *words = buf->vaddr;
    for (size_t i = 0; i < buf->size / sizeof(uint32_t); i++) {
        words[i] = 0xC0DE0000u + (uint32_t) i;
    }
    for (size_t i = 0; i < buf->size / sizeof(uint32_t); i++) {
        if (words[i] != 0xC0DE0000u + (uint32_t) i) {
            ZF_LOGE("patron word distinto en offset %zu", i);
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Test                                                                      */
/* ------------------------------------------------------------------------- */

static int test_dma_manager(env_t env)
{
    dma_manager_t dma;
    test_eq(dma_manager_init(&dma, &env->vka, &env->vspace), 0);

    /* ---- 1. allocacion basica de 2 paginas, alineacion y paddr ---- */
    dma_buf_t buf = dma_alloc(&dma, 2 * PAGE_SIZE_4K, PAGE_SIZE_4K);
    ZF_LOGI("DMA0001: mecanismo paddr = %s",
            dma.paddr_fallback_count ? "seL4_ARCH_Page_GetAddress (fallback)" : "vka_utspace_paddr");
    test_assert(buf.vaddr != NULL);
    test_assert(buf.paddr != 0);
    test_eq(buf.size, 2 * PAGE_SIZE_4K);
    /* IS_ALIGNED toma el segundo argumento en BITS (utils/arith.h:36) */
    test_assert(IS_ALIGNED((uintptr_t) buf.vaddr, PAGE_BITS_4K));
    test_assert(IS_ALIGNED(buf.paddr, PAGE_BITS_4K));
    test_assert(dma_range_is_valid(&dma, buf.paddr, buf.size));
    test_assert(!dma_range_is_valid(&dma, buf.paddr, 0));
    test_assert(!dma_range_is_valid(&dma, buf.paddr + buf.size, 1));
    test_assert(!dma_range_is_valid(&dma, buf.paddr, SIZE_MAX));

    /*
     * Verificar el paddr calculado contra el que reporta el kernel para cada
     * frame (x86: seL4_X86_Page_GetAddress, kernel vspace.c:1098-1104).
     */
    for (size_t i = 0; i < buf.size / PAGE_SIZE_4K; i++) {
        seL4_CPtr frame = vspace_get_cap(&env->vspace,
                                        (uint8_t *) buf.vaddr + i * PAGE_SIZE_4K);
        test_assert(frame != 0);
        seL4_ARCH_Page_GetAddress_t got = seL4_ARCH_Page_GetAddress(frame);
        test_error_eq(got.error, seL4_NoError);
        test_eq((uintptr_t) got.paddr, buf.paddr + i * PAGE_SIZE_4K);
    }

    /* ---- 2. escritura/lectura sobre el mapeo uncached ---- */
    test_eq(dma_test_pattern(&buf), 0);

    /* ---- 3. dos regiones no se solapan ni en vaddr ni en paddr ---- */
    dma_buf_t buf2 = dma_alloc(&dma, PAGE_SIZE_4K, 0);
    test_assert(buf2.vaddr != NULL);
    test_assert(buf2.paddr != 0);
    test_assert(!dma_bufs_overlap(&buf, &buf2));
    test_assert(!dma_paddrs_overlap(&buf, &buf2));

    /* ---- 4. bounce buffer: ida, "dispositivo", vuelta ---- */
    static uint8_t client_src[BOUNCE_SIZE] __attribute__((aligned(64)));
    static uint8_t client_dst[BOUNCE_SIZE] __attribute__((aligned(64)));
    bounce_buffer_t bounce;
    test_eq(bounce_init(&bounce, &dma, BOUNCE_SIZE), 0);
    test_assert(bounce.ready);

    for (size_t i = 0; i < BOUNCE_SIZE; i++) {
        client_src[i] = (uint8_t) (i * 13u + 5u);
        client_dst[i] = 0;
    }
    memset(client_dst, 0, sizeof(client_dst));

    test_eq(bounce_copy_to_dma(&bounce, client_src, BOUNCE_SIZE), 0);
    test_eq(memcmp(bounce.dma_buf.vaddr, client_src, BOUNCE_SIZE), 0);

    /* Simular lo que escribria el dispositivo en la region DMA */
    volatile uint8_t *dma_bytes = bounce.dma_buf.vaddr;
    for (size_t i = 0; i < BOUNCE_SIZE; i++) {
        dma_bytes[i] ^= 0xFF;
    }

    test_eq(bounce_copy_from_dma(&bounce, client_dst, BOUNCE_SIZE), 0);
    for (size_t i = 0; i < BOUNCE_SIZE; i++) {
        test_assert(client_dst[i] == (uint8_t) ((i * 13u + 5u) ^ 0xFF));
    }

    /* Validaciones del bounce: tamano, punteros y estado */
    test_eq(bounce_copy_to_dma(&bounce, client_src, BOUNCE_SIZE + 1), -1);
    test_eq(bounce_copy_to_dma(&bounce, NULL, 1), -1);
    test_eq(bounce_copy_to_dma(&bounce, client_src, 0), -1);
    test_eq(bounce_copy_from_dma(&bounce, NULL, 1), -1);
    test_eq(bounce_copy_from_dma(&bounce, client_dst, BOUNCE_SIZE + 1), -1);
    test_eq(bounce_destroy(&bounce), 0);
    test_eq(bounce_copy_to_dma(&bounce, client_src, 1), -1);

    /* ---- 5. casos de error del allocator ---- */
    dma_buf_t bad = dma_alloc(&dma, 0, 0);
    test_assert(bad.vaddr == NULL);

    bad = dma_alloc(&dma, DMA_MAX_ALLOC_BYTES + PAGE_SIZE_4K, PAGE_SIZE_4K);
    test_assert(bad.vaddr == NULL);

    bad = dma_alloc(&dma, PAGE_SIZE_4K, 2 * PAGE_SIZE_4K);
    test_assert(bad.vaddr == NULL);

    bad = dma_alloc(&dma, PAGE_SIZE_4K, 3 * PAGE_SIZE_4K); /* no potencia de 2 */
    test_assert(bad.vaddr == NULL);

    /* free de un buffer nunca asignado */
    dma_buf_t bogus = { .vaddr = &dma, .paddr = 0x1000, .size = PAGE_SIZE_4K };
    test_eq(dma_free(&dma, &bogus), -1);
    test_eq(dma_free(&dma, NULL), -1);

    /* ---- 6. size no multiplo de pagina se redondea ---- */
    dma_buf_t tiny = dma_alloc(&dma, 1, 0);
    test_assert(tiny.vaddr != NULL);
    test_eq(tiny.size, PAGE_SIZE_4K);
    test_eq(dma_free(&dma, &tiny), 0);

    /* ---- 7. free normal y doble free ---- */
    test_eq(dma_free(&dma, &buf2), 0);
    test_eq(dma_free(&dma, &buf2), -1); /* doble free */
    test_eq(dma_free(&dma, &buf), 0);

    /* El slot liberado se puede reutilizar */
    dma_buf_t reused = dma_alloc(&dma, PAGE_SIZE_4K, PAGE_SIZE_4K);
    test_assert(reused.vaddr != NULL);
    test_eq(dma_free(&dma, &reused), 0);

    return sel4test_get_result();
}
DEFINE_TEST(DMA0001, "DMA manager: alloc/free, uncached, bounce buffer y validacion", test_dma_manager, true)
