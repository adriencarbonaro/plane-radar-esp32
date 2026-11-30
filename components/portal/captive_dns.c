#include "captive_dns.h"

#include <esp_check.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static const char* TAG = "dns";

#define DNS_PORT 53
#define HEADER_LEN 12
#define ANSWER_LEN 16

/** Start and stop are called from one task (the network manager). */
static TaskHandle_t s_task;
static atomic_bool s_run;
/** Given by the server task when it exits. */
static SemaphoreHandle_t s_exited;

/** Turns the query into a reply in place. Returns its size, 0 if invalid. */
static size_t build_reply(uint8_t* pkt, size_t len, size_t capacity)
{
    // Standard query (QR=0, opcode=0) with exactly one question.
    if (len < HEADER_LEN || (pkt[2] & 0xF8) != 0 || pkt[4] != 0 || pkt[5] != 1)
    {
        return 0;
    }
    size_t pos = HEADER_LEN;
    while (pos < len && pkt[pos] != 0)
    {
        if ((pkt[pos] & 0xC0) != 0)
        {
            return 0;
        }
        pos += pkt[pos] + 1;
    }
    if (pos + 5 > len)
    {
        return 0;
    }
    const bool is_a = pkt[pos + 1] == 0 && pkt[pos + 2] == 1;
    const size_t end = pos + 5;  // terminating zero + QTYPE + QCLASS

    pkt[2] = 0x80 | (pkt[2] & 0x01);  // response, copy RD
    pkt[3] = 0x80;
    memset(&pkt[6], 0, 6);  // AN, NS, AR
    if (!is_a || end + ANSWER_LEN > capacity)
    {
        return end;  // AAAA etc.: empty answer
    }
    pkt[7] = 1;
    static const uint8_t answer[ANSWER_LEN] = {
        0xC0,
        0x0C,  // pointer to the queried name
        0x00,
        0x01,
        0x00,
        0x01,  // type A, class IN
        0x00,
        0x00,
        0x00,
        0x0A,  // TTL 10 s
        0x00,
        0x04,
        192,
        168,
        4,
        1,  // PORTAL_AP_IP
    };
    memcpy(&pkt[end], answer, ANSWER_LEN);
    return end + ANSWER_LEN;
}

static void dns_task(void* arg)
{
    const int sock = (int)(intptr_t)arg;
    uint8_t pkt[512];
    while (atomic_load(&s_run))
    {
        struct sockaddr_in from = {0};
        socklen_t from_len = sizeof(from);
        const int n = recvfrom(sock,
                               pkt,
                               sizeof(pkt),
                               0,
                               (struct sockaddr*)&from,
                               &from_len);
        if (n <= 0 || !atomic_load(&s_run))
        {
            continue;
        }
        const size_t out = build_reply(pkt, (size_t)n, sizeof(pkt));
        if (out > 0)
        {
            sendto(sock, pkt, out, 0, (struct sockaddr*)&from, from_len);
        }
    }
    close(sock);
    xSemaphoreGive(s_exited);
    vTaskDelete(NULL);
}

esp_err_t captive_dns_start(void)
{
    if (s_task != NULL)
    {
        return ESP_OK;
    }
    if (s_exited == NULL)
    {
        s_exited = xSemaphoreCreateBinary();
        ESP_RETURN_ON_FALSE(s_exited, ESP_ERR_NO_MEM, TAG, "no semaphore");
    }

    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ESP_RETURN_ON_FALSE(sock >= 0, ESP_FAIL, TAG, "socket failed");
    const struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (const struct sockaddr*)&addr, sizeof(addr)) != 0)
    {
        close(sock);
        ESP_LOGE(TAG, "bind failed");
        return ESP_FAIL;
    }
    // Safety net only: stop() wakes the task with a datagram.
    const struct timeval timeout = {.tv_sec = 1};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    atomic_store(&s_run, true);
    if (xTaskCreate(dns_task, "dns", 3072, (void*)(intptr_t)sock, 2, &s_task) !=
        pdPASS)
    {
        close(sock);
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void captive_dns_stop(void)
{
    if (s_task == NULL)
    {
        return;
    }
    atomic_store(&s_run, false);
    // Wake recvfrom() with a datagram to ourselves.
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock >= 0)
    {
        const struct sockaddr_in to = {
            .sin_family = AF_INET,
            .sin_port = htons(DNS_PORT),
            .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        };
        const uint8_t wake = 0;
        sendto(sock, &wake, 1, 0, (const struct sockaddr*)&to, sizeof(to));
        close(sock);
    }
    if (xSemaphoreTake(s_exited, pdMS_TO_TICKS(3000)) != pdTRUE)
    {
        ESP_LOGE(TAG, "server task did not exit");
    }
    s_task = NULL;
}
