#include "services/dns_server.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace services::dns
{
namespace
{

std::atomic<bool> s_run{false};
std::atomic<bool> s_alive{false};

constexpr size_t kHeaderLen = 12;
constexpr size_t kAnswerLen = 16;

/** Turns the query into a reply in place. Returns its size, 0 if invalid. */
size_t buildReply(uint8_t* pkt, size_t len, size_t capacity)
{
    // Standard query (QR=0, opcode=0) with exactly one question.
    if (len < kHeaderLen || (pkt[2] & 0xF8) != 0 || pkt[4] != 0 || pkt[5] != 1)
    {
        return 0;
    }
    size_t pos = kHeaderLen;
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
    if (!is_a || end + kAnswerLen > capacity)
    {
        return end;  // AAAA etc.: empty answer
    }
    pkt[7] = 1;
    static const uint8_t kAnswer[kAnswerLen] = {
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
        1};
    memcpy(&pkt[end], kAnswer, kAnswerLen);
    return end + kAnswerLen;
}

void task(void*)
{
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (sock >= 0 &&
        bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0)
    {
        timeval tv = {0, 200000};
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        uint8_t pkt[512];
        while (s_run)
        {
            sockaddr_in from = {};
            socklen_t from_len = sizeof(from);
            const int n = recvfrom(sock,
                                   pkt,
                                   sizeof(pkt),
                                   0,
                                   reinterpret_cast<sockaddr*>(&from),
                                   &from_len);
            if (n <= 0)
            {
                continue;
            }
            const size_t out = buildReply(pkt, n, sizeof(pkt));
            if (out > 0)
            {
                sendto(sock,
                       pkt,
                       out,
                       0,
                       reinterpret_cast<sockaddr*>(&from),
                       from_len);
            }
        }
    }
    else
    {
        ESP_LOGE("dns", "socket/bind failed");
    }
    if (sock >= 0)
    {
        close(sock);
    }
    s_alive = false;
    vTaskDelete(nullptr);
}

}  // namespace

void start()
{
    if (s_alive)
    {
        return;
    }
    s_run = true;
    s_alive = true;
    if (xTaskCreate(task, "dns", 3072, nullptr, 2, nullptr) != pdPASS)
    {
        s_alive = false;
    }
}

void stop()
{
    s_run = false;
    while (s_alive)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

}  // namespace services::dns
