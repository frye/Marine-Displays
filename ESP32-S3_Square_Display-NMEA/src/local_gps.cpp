#include "local_gps.h"

#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace {
constexpr uart_port_t GPS_UART = UART_NUM_1;
constexpr unsigned EVENT_CAPACITY = 32, UART_EVENTS = 16;
constexpr unsigned RX_BYTES = 2048, TASK_STACK = 4096;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
LocalGpsStatus status;
LocalGpsEvent events[EVENT_CAPACITY];
unsigned head = 0, count = 0;
bool changing = false, alive = false, stop_requested = false, driver_owned = false;
QueueHandle_t uart_events = nullptr;

uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void error(const char* operation, esp_err_t result = ESP_OK) {
    char message[sizeof(status.error)] = {};
    if (result == ESP_OK) snprintf(message, sizeof(message), "%s", operation);
    else snprintf(message, sizeof(message), "%s: %s", operation, esp_err_to_name(result));
    portENTER_CRITICAL(&lock);
    memcpy(status.error, message, sizeof(status.error));
    status.error[sizeof(status.error) - 1] = 0;
    portEXIT_CRITICAL(&lock);
}

void enqueue(const LocalGpsEvent& event) {
    portENTER_CRITICAL(&lock);
    if (count < EVENT_CAPACITY) {
        events[(head + count) % EVENT_CAPACITY] = event;
        ++count;
    } else {
        ++status.queue_overflow;
        snprintf(status.error, sizeof(status.error), "GPS event queue full (newest event dropped)");
    }
    portEXIT_CRITICAL(&lock);
}

class GpsSink final : public nmea0183::Sink {
    uint32_t timestamp_ = 0;
public:
    void gps_sentence(uint32_t timestamp) override {
        timestamp_ = timestamp;
        portENTER_CRITICAL(&lock);
        status.communicating = true;
        status.last_sentence_ms = timestamp;
        ++status.accepted;
        portEXIT_CRITICAL(&lock);
    }
    void invalid_position(uint32_t timestamp) override {
        LocalGpsEvent event;
        event.type = LocalGpsEventType::InvalidPosition;
        event.timestamp = timestamp;
        enqueue(event);
    }
    void position(double latitude, double longitude) override {
        LocalGpsEvent event;
        event.type = LocalGpsEventType::Position;
        event.timestamp = timestamp_;
        event.latitude = latitude;
        event.longitude = longitude;
        enqueue(event);
    }
    void value(nmea0183::Field field, double value) override {
        using nmea0183::Field;
        if (field != Field::Sog && field != Field::Cog && field != Field::Altitude &&
            field != Field::Satellites && field != Field::Hdop) return;
        LocalGpsEvent event;
        event.type = LocalGpsEventType::Value;
        event.timestamp = timestamp_;
        event.field = field;
        event.value = value;
        enqueue(event);
    }
    void datetime(const char* iso8601) override {
        LocalGpsEvent event;
        event.type = LocalGpsEventType::Datetime;
        event.timestamp = timestamp_;
        snprintf(event.datetime, sizeof(event.datetime), "%s", iso8601);
        enqueue(event);
    }
    void ais(const nmea0183::AisReport&) override {}
} sink;
nmea0183::Decoder decoder(sink, true);

bool stopping() {
    portENTER_CRITICAL(&lock);
    bool stop = stop_requested;
    portEXIT_CRITICAL(&lock);
    return stop;
}

bool discard_input() {
    decoder.reset(); // Never join sentence fragments across data loss.
    const esp_err_t result = uart_flush_input(GPS_UART);
    if (result != ESP_OK) { error("uart_flush_input", result); return false; }
    if (xQueueReset(uart_events) != pdPASS) { error("UART event queue reset failed"); return false; }
    return true;
}

void worker(void*) {
    uint8_t bytes[256];
    bool healthy = true;
    while (!stopping() && healthy) {
        uart_event_t event;
        // A full driver event queue may have lost ISR notifications. Treat
        // saturation conservatively as data loss, rather than silently splice.
        bool saturated = uxQueueMessagesWaiting(uart_events) >= UART_EVENTS;
        bool received = !saturated &&
            xQueueReceive(uart_events, &event, pdMS_TO_TICKS(20)) == pdTRUE;
        if (stopping()) break;
        bool overflow = saturated || (received &&
            (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL));
        if (overflow) {
            portENTER_CRITICAL(&lock);
            ++status.uart_overflow;
            portEXIT_CRITICAL(&lock);
            error(saturated ? "UART event queue saturated" : "UART RX overflow");
            healthy = discard_input();
        } else if (received && (event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR ||
                                event.type == UART_BREAK)) {
            error("UART framing/parity/break error");
            healthy = discard_input();
        } else {
            // Poll as well as consuming notifications: missed DATA notifications
            // must not strand bytes. Each iteration has a fixed read/decode bound.
            int size = uart_read_bytes(GPS_UART, bytes, sizeof(bytes), 0);
            if (size < 0) { error("uart_read_bytes failed"); break; }
            if (size) {
                uint32_t bad_before = decoder.counters().bad;
                decoder.feed(bytes, static_cast<size_t>(size), now_ms());
                portENTER_CRITICAL(&lock);
                status.bad += decoder.counters().bad - bad_before;
                portEXIT_CRITICAL(&lock);
            }
        }
        vTaskDelay(1); // Yield even under a continuous/noisy stream.
    }
    portENTER_CRITICAL(&lock);
    alive = false;
    status.started = false;
    portEXIT_CRITICAL(&lock);
    vTaskDelete(nullptr);
}

bool delete_driver() {
    if (!driver_owned) return true;
    esp_err_t result = uart_driver_delete(GPS_UART);
    if (result != ESP_OK) { error("uart_driver_delete", result); return false; }
    driver_owned = false;
    uart_events = nullptr;
    return true;
}

bool finish_change(bool result) {
    portENTER_CRITICAL(&lock);
    changing = false;
    portEXIT_CRITICAL(&lock);
    return result;
}
} // namespace

bool local_gps_start(bool enabled) {
    portENTER_CRITICAL(&lock);
    if (changing) { portEXIT_CRITICAL(&lock); return false; }
    changing = true;
    status.enabled = enabled;
    bool running = alive;
    bool stopping_now = stop_requested;
    if (!enabled) stop_requested = true;
    portEXIT_CRITICAL(&lock);
    if (enabled && running) {
        if (stopping_now) error("GPS task is still stopping");
        return finish_change(!stopping_now);
    }
    if (!enabled) {
        uint32_t start = now_ms();
        while (running && now_ms() - start < 1000) {
            vTaskDelay(1);
            portENTER_CRITICAL(&lock);
            running = alive;
            portEXIT_CRITICAL(&lock);
        }
        if (running) { error("GPS task stop timed out"); return finish_change(false); }
        bool ok = delete_driver();
        portENTER_CRITICAL(&lock);
        head = count = 0;
        portEXIT_CRITICAL(&lock);
        return finish_change(ok);
    }
    if (!delete_driver()) return finish_change(false);
    portENTER_CRITICAL(&lock);
    status = LocalGpsStatus();
    status.enabled = true;
    stop_requested = false;
    head = count = 0;
    portEXIT_CRITICAL(&lock);
    decoder.reset();
    // UART1 must be exclusively owned; never touch an already-installed driver.
    if (uart_is_driver_installed(GPS_UART)) {
        error("UART1 already in use");
        return finish_change(false);
    }
    esp_err_t result = uart_driver_install(GPS_UART, RX_BYTES, 0, UART_EVENTS, &uart_events, 0);
    if (result != ESP_OK) { error("uart_driver_install (including allocation)", result); return finish_change(false); }
    driver_owned = true;
    uart_config_t config = {};
    config.baud_rate = 38400;
    config.data_bits = UART_DATA_8_BITS;
    config.parity = UART_PARITY_DISABLE;
    config.stop_bits = UART_STOP_BITS_1;
    config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    config.source_clk = UART_SCLK_APB;
    result = uart_param_config(GPS_UART, &config);
    // IDF 4.4.7 uart_set_pin only configures a pin when its argument >= 0.
    // Unlike HardwareSerial.begin(), this does not substitute a default TX.
    if (result == ESP_OK)
        result = uart_set_pin(GPS_UART, UART_PIN_NO_CHANGE, 43, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (result == ESP_OK) result = uart_flush_input(GPS_UART);
    if (result == ESP_OK && xQueueReset(uart_events) != pdPASS) result = ESP_FAIL;
    if (result != ESP_OK) {
        error("UART RX configuration", result);
        delete_driver();
        return finish_change(false);
    }
    portENTER_CRITICAL(&lock);
    status.started_ms = now_ms();
    status.started = alive = true;
    portEXIT_CRITICAL(&lock);
    if (xTaskCreate(worker, "local_gps", TASK_STACK, nullptr, 1, nullptr) != pdPASS) {
        portENTER_CRITICAL(&lock);
        status.started = alive = false;
        portEXIT_CRITICAL(&lock);
        error("GPS task allocation failed");
        delete_driver();
        return finish_change(false);
    }
    return finish_change(true);
}

bool local_gps_pop(LocalGpsEvent& event) {
    portENTER_CRITICAL(&lock);
    bool available = count != 0;
    if (available) {
        event = events[head];
        head = (head + 1) % EVENT_CAPACITY;
        --count;
    }
    portEXIT_CRITICAL(&lock);
    return available;
}

LocalGpsStatus local_gps_status() {
    portENTER_CRITICAL(&lock);
    LocalGpsStatus result = status;
    portEXIT_CRITICAL(&lock);
    return result;
}
