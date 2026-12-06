// license:BSD-3-Clause
// copyright-holders:Fabio Priuli, Ariane Fugmann
/***************************************************************************

    Konami 056230 LAN controller device

***************************************************************************/

#ifndef MAME_MACHINE_K056230_H
#define MAME_MACHINE_K056230_H

#pragma once

#include <deque>


class k056230_device : public device_t
{
public:
	// construction/destruction
	k056230_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock = 0U);

	auto irq_cb() { return m_irq_cb.bind(); }

	// link to another LANC of the same machine instead of the network
	void set_peer(const char *tag) { m_peer.set_tag(tag); }

	u8 ram_r(offs_t offset);
	void ram_w(offs_t offset, u8 data);

	virtual void regs_map(address_map &map) ATTR_COLD;

protected:
	k056230_device(const machine_config &mconfig, device_type type, const char *tag, device_t *owner, u32 clock);

	// device-level overrides
	virtual void device_start() override ATTR_COLD;
	virtual void device_stop() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

	memory_share_creator<u8> m_ram;

	devcb_write_line m_irq_cb;
	bool m_irq_enable;
	int m_irq_state;
	u8 m_status;

	// raw access to the network link for subclasses with their own framing
	bool link_connected();
	bool link_receive(u8 *buffer, unsigned size);
	void link_send(u8 *buffer, unsigned size);

	optional_device<k056230_device> m_peer;
	std::deque<u8> m_peer_rx;

private:
	emu_timer *m_tick_timer;

	class context;
	std::unique_ptr<context> m_context;

	u8 m_buffer[0x101];
	bool m_linkenable;
	bool m_linkmaster;
	u8 m_linkid;
	u8 m_linkidm;
	u8 m_linksize;
	u8 m_txmode;

	TIMER_CALLBACK_MEMBER(tick_timer_callback);

	void set_irq(int state);
	void set_mode(u8 data);
	void set_ctrl(u8 data);
	void comm_tick();
	void comm_send(u8 idx, unsigned frame_size, unsigned data_size);
	unsigned read_frame(unsigned data_size);
	void send_frame(unsigned data_size);
};

class k056230_viper_device : public k056230_device
{
public:
	// construction/destruction
	k056230_viper_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock = 0);

	virtual void regs_map(address_map &map) override ATTR_COLD;

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

private:
	static constexpr unsigned MAX_PAYLOAD = 0x400;

	TIMER_CALLBACK_MEMBER(link_tick);

	unsigned payload_size() const { return 16U << ((m_control >> 4) & 7); }
	void update_irq();
	void receive_frame(u8 slot);

	emu_timer *m_link_timer;
	u8 m_mode;
	u8 m_control;
	u8 m_irq_on;
	u8 m_received;
	bool m_pending;
	bool m_send;
	u8 m_frame[2 + MAX_PAYLOAD];
};

// device type definition
DECLARE_DEVICE_TYPE(K056230, k056230_device)
DECLARE_DEVICE_TYPE(K056230_VIPER, k056230_viper_device)

#endif // MAME_MACHINE_K056230_H
