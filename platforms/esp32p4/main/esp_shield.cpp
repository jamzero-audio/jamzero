#include "esp_shield.hpp"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace jamzero::esp {

namespace {
constexpr int kI2cTimeoutMs = 50;
constexpr uint32_t kI2cSpeedHz = 400000;
constexpr uint32_t kI2sTimeoutMs = 20;

// ISR callback of the RX channel: the DMA had to overwrite received frames nobody had read
bool onRxOverflow(i2s_chan_handle_t, i2s_event_data_t*, void* context) {
    static_cast<EspI2sPort*>(context)->noteRxOverrun();
    return false;
}
// Every DMA buffer was sent and none was written again: the output plays silence (auto clear) until the next write
bool onTxUnderrun(i2s_chan_handle_t, i2s_event_data_t*, void* context) {
    static_cast<EspI2sPort*>(context)->noteTxUnderrun();
    return false;
}
}  // namespace

EspI2cBus::~EspI2cBus() {
    for (auto& s : slots_) {
        if (s.handle) i2c_master_bus_rm_device(s.handle);
    }
    if (bus_) i2c_del_master_bus(bus_);
}

bool EspI2cBus::init(std::string* error) {
    i2c_master_bus_config_t cfg = {};
    cfg.i2c_port = I2C_NUM_0;
    cfg.sda_io_num = static_cast<gpio_num_t>(ShieldPins::kSda);
    cfg.scl_io_num = static_cast<gpio_num_t>(ShieldPins::kScl);
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt = 7;
    cfg.flags.enable_internal_pullup = false;  // the dev board has 2.2 kohm pull-ups
    const esp_err_t e = i2c_new_master_bus(&cfg, &bus_);
    if (e != ESP_OK && error) *error = "i2c_new_master_bus failed: " + std::to_string(static_cast<int>(e));
    return e == ESP_OK;
}

i2c_master_dev_t* EspI2cBus::device(uint8_t address) {
    if (!bus_) return nullptr;
    for (auto& s : slots_) {
        if (s.handle && s.address == address) return s.handle;
    }
    for (auto& s : slots_) {
        if (s.handle) continue;
        i2c_device_config_t cfg = {};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = address;
        cfg.scl_speed_hz = kI2cSpeedHz;
        if (i2c_master_bus_add_device(bus_, &cfg, &s.handle) != ESP_OK) return nullptr;
        s.address = address;
        return s.handle;
    }
    return nullptr;
}

bool EspI2cBus::writeRegister(uint8_t address, uint8_t reg, uint8_t value) {
    i2c_master_dev_t* dev = device(address);
    if (!dev) return false;
    const uint8_t data[2] = {reg, value};
    return i2c_master_transmit(dev, data, sizeof(data), kI2cTimeoutMs) == ESP_OK;
}

bool EspI2cBus::readRegister(uint8_t address, uint8_t reg, uint8_t& value) {
    i2c_master_dev_t* dev = device(address);
    if (!dev) return false;
    return i2c_master_transmit_receive(dev, &reg, 1, &value, 1, kI2cTimeoutMs) == ESP_OK;
}

bool EspI2cBus::probe(uint8_t address) {
    return bus_ && i2c_master_probe(bus_, address, kI2cTimeoutMs) == ESP_OK;
}

bool EspI2cBus::transfer(uint8_t address, const uint8_t* tx, size_t txBytes, uint8_t* rx, size_t rxBytes) {
    i2c_master_dev_t* dev = device(address);
    if (!dev) return false;
    if (rxBytes == 0) return i2c_master_transmit(dev, tx, txBytes, kI2cTimeoutMs) == ESP_OK;
    return i2c_master_transmit_receive(dev, tx, txBytes, rx, rxBytes, kI2cTimeoutMs) == ESP_OK;
}

bool EspBoardPins::init() {
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ull << ShieldPins::kLineMode;
    cfg.mode = GPIO_MODE_OUTPUT;
    if (gpio_config(&cfg) != ESP_OK) return false;
    return gpio_set_level(static_cast<gpio_num_t>(ShieldPins::kLineMode), 1) == ESP_OK;
}

void EspBoardPins::setLineMode(bool line) { gpio_set_level(static_cast<gpio_num_t>(ShieldPins::kLineMode), line ? 1 : 0); }

void EspDelay::delayMs(uint32_t ms) {
    const TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks > 0 ? ticks : 1);
}

EspI2sPort::~EspI2sPort() { stop(); }

bool EspI2sPort::start() {
    if (running_) return true;
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = dmaBuffers_;
    chan.auto_clear = true;  // a late block gives silence, not the previous block played again
    chan.dma_frame_num = blockFrames_;
    if (i2s_new_channel(&chan, &tx_, &rx_) != ESP_OK) return false;

    i2s_std_config_t cfg = {};
    cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate_);  // MCLK = 256 x fs
    cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    cfg.gpio_cfg.mclk = static_cast<gpio_num_t>(ShieldPins::kMclk);
    cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(ShieldPins::kBclk);
    cfg.gpio_cfg.ws = static_cast<gpio_num_t>(ShieldPins::kWs);
    cfg.gpio_cfg.dout = static_cast<gpio_num_t>(ShieldPins::kDout);
    cfg.gpio_cfg.din = static_cast<gpio_num_t>(ShieldPins::kDin);

    bool ok = i2s_channel_init_std_mode(tx_, &cfg) == ESP_OK && i2s_channel_init_std_mode(rx_, &cfg) == ESP_OK;
    if (ok) {
        i2s_event_callbacks_t callbacks = {};
        callbacks.on_recv_q_ovf = onRxOverflow;
        ok = i2s_channel_register_event_callback(rx_, &callbacks, this) == ESP_OK;
        i2s_event_callbacks_t txCallbacks = {};
        txCallbacks.on_send_q_ovf = onTxUnderrun;
        ok = ok && i2s_channel_register_event_callback(tx_, &txCallbacks, this) == ESP_OK;
    }
    ok = ok && i2s_channel_enable(tx_) == ESP_OK && i2s_channel_enable(rx_) == ESP_OK;
    if (!ok) {
        stop();
        return false;
    }
    running_ = true;
    return true;
}

void EspI2sPort::stop() {
    if (rx_) {
        i2s_channel_disable(rx_);
        i2s_del_channel(rx_);
        rx_ = nullptr;
    }
    if (tx_) {
        i2s_channel_disable(tx_);
        i2s_del_channel(tx_);
        tx_ = nullptr;
    }
    running_ = false;
}

bool EspI2sPort::read(int32_t* interleaved, uint32_t frames) noexcept {
    if (!rx_) return false;
    const size_t bytes = static_cast<size_t>(frames) * device::kI2sChannels * sizeof(int32_t);
    size_t got = 0;
    const esp_err_t e = i2s_channel_read(rx_, interleaved, bytes, &got, kI2sTimeoutMs);
    if (e != ESP_OK || got != bytes) return false;
    framesRead_.fetch_add(frames, std::memory_order_relaxed);
    return true;
}

bool EspI2sPort::write(const int32_t* interleaved, uint32_t frames) noexcept {
    if (!tx_) return false;
    const size_t bytes = static_cast<size_t>(frames) * device::kI2sChannels * sizeof(int32_t);
    size_t put = 0;
    const esp_err_t e = i2s_channel_write(tx_, interleaved, bytes, &put, kI2sTimeoutMs);
    if (e != ESP_OK || put != bytes) {
        writeTimeouts_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    framesWritten_.fetch_add(frames, std::memory_order_relaxed);
    return true;
}

device::I2sStats EspI2sPort::stats() const noexcept {
    device::I2sStats s;
    s.framesRead = framesRead_.load(std::memory_order_relaxed);
    s.framesWritten = framesWritten_.load(std::memory_order_relaxed);
    s.rxOverruns = rxOverruns_.load(std::memory_order_relaxed);
    s.txTimeouts = writeTimeouts_.load(std::memory_order_relaxed);
    s.txUnderruns = txUnderruns_.load(std::memory_order_relaxed);
    return s;
}

}  // namespace jamzero::esp
