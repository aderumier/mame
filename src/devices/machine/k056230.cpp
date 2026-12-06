// license:BSD-3-Clause
// copyright-holders:Fabio Priuli, Ariane Fugmann
/**************************************************************************************************

Konami IC 056230 (LANC) / KS40011

Device Notes:
-The custom IC itself
-64k shared ram
-LS161 4-bit binary counter
-PAL(056787) for racinfrc's sub board and plygonet.cpp
-PAL(056787A) for zr107.cpp, gticlub.cpp and thunderh's I/O board
-HYC2485S RS485 transceiver

TODO:
- "manual" TX/RX mode
- LANC part name for konami/viper.cpp

**************************************************************************************************/

#include "emu.h"
#include "k056230.h"

#include "emuopts.h"
#include "endianness.h"

#include "asio.h"

#include <iostream>

#define LOG_REG_READS   (1U << 1)
#define LOG_REG_WRITES  (1U << 2)
#define LOG_RAM_READS   (1U << 3)
#define LOG_RAM_WRITES  (1U << 4)
#define LOG_UNKNOWNS    (1U << 5)
#define LOG_ALL (LOG_REG_READS | LOG_REG_WRITES | LOG_RAM_READS | LOG_RAM_WRITES | LOG_UNKNOWNS)

#define VERBOSE (0)
#include "logmacro.h"

class k056230_device::context
{
public:
	context(k056230_device &device) :
		m_device(device),
		m_acceptor(m_ioctx),
		m_sock_rx(m_ioctx),
		m_sock_tx(m_ioctx),
		m_timeout_tx(m_ioctx),
		m_stopping(false),
		m_state_rx(0U),
		m_state_tx(0U),
		m_sending(false),
		m_rx_discard(UINT_MAX)
	{
	}

	void start()
	{

		m_thread = std::thread(
				[this] ()
				{
					LOG("network thread started\n");
					try {
						m_ioctx.run();
					} catch (const std::exception& e) {
						LOG("Exception in network thread: %s\n", e.what());
					} catch (...) { // Catch any other unknown exceptions
						LOG("Unknown exception in network thread\n");
					}
					LOG("network thread completed\n");
				});
	}

	void reset(std::string localhost, std::string localport, std::string remotehost, std::string remoteport)
	{
		asio::post(m_ioctx, 
				[this, localhost = std::move(localhost), localport = std::move(localport), remotehost = std::move(remotehost), remoteport = std::move(remoteport)] ()
				{
					std::error_code err;
					asio::ip::tcp::resolver resolver(m_ioctx);

					for (auto &&resolveIte : resolver.resolve(localhost, localport, asio::ip::tcp::resolver::flags::address_configured, err))
					{
						m_localaddr = resolveIte.endpoint();
						LOG("localhost = %s\n", *m_localaddr);
					}
					if (err)
					{
						LOG("localhost resolve error: %s\n", err.message());
					}

					for (auto &&resolveIte : resolver.resolve(remotehost, remoteport, asio::ip::tcp::resolver::flags::address_configured, err))
					{
						m_remoteaddr = resolveIte.endpoint();
						LOG("remotehost = %s\n", *m_remoteaddr);
					}
					if (err)
					{
						LOG("remotehost resolve error: %s\n", err.message());
					}

					if (m_acceptor.is_open())
						m_acceptor.close(err);
					if (m_sock_rx.is_open())
						m_sock_rx.close(err);
					if (m_sock_tx.is_open())
						m_sock_tx.close(err);
					m_timeout_tx.cancel();
					m_state_rx.store(0);
					m_state_tx.store(0);
					// what was queued for or received from the old connections is stale
					m_fifo_tx.consume(m_fifo_tx.used());
					m_rx_discard.store(m_fifo_rx.write_position(), std::memory_order_release);
					start_accept();
					start_connect();
				});
	}

	void stop()
	{
		asio::post(m_ioctx, 
				[this] ()
				{
					m_stopping = true;
					std::error_code err;
					if (m_acceptor.is_open())
						m_acceptor.close(err);
					if (m_sock_rx.is_open())
						m_sock_rx.close(err);
					if (m_sock_tx.is_open())
						m_sock_tx.close(err);
					m_timeout_tx.cancel();
					m_state_rx.store(0);
					m_state_tx.store(0);
					m_ioctx.stop();
				});
		m_work_guard.reset();
		if (m_thread.joinable()) {
			m_thread.join();
		}
	}

	void check_sockets()
	{
	}

	bool connected()
	{
		return m_state_rx.load() == 2 && m_state_tx.load() == 2;
	}

	unsigned receive(uint8_t *buffer, unsigned data_size)
	{
		// drop what was left over from a lost connection (the network thread only marks it)
		unsigned const discard = m_rx_discard.exchange(UINT_MAX, std::memory_order_acquire);
		if (discard != UINT_MAX)
			m_fifo_rx.discard_to(discard);

		if (m_state_rx.load() < 2)
			return UINT_MAX;

		if (data_size > m_fifo_rx.used())
			return 0;

		return m_fifo_rx.read(&buffer[0], data_size, false);
	}

	unsigned send(uint8_t *buffer, unsigned data_size)
	{
		if (m_state_tx.load() < 2)
			return UINT_MAX;

		if (data_size > m_fifo_tx.free())
		{
			LOG("TX buffer overflow\n");
			return UINT_MAX;
		}

		m_fifo_tx.write(&buffer[0], data_size);
		if (!m_sending.exchange(true))
			asio::post(m_ioctx,
					[this] ()
					{
						start_send_tx();
					});
		return data_size;
	}

private:
	class fifo
	{
	public:
		fifo() :
			m_wp(0),
			m_rp(0)
		{
		}

		unsigned write(uint8_t* buffer, unsigned data_size)
		{
			unsigned current_rp = m_rp.load(std::memory_order_acquire);
			unsigned current_wp = m_wp.load(std::memory_order_relaxed);

			// calculate free space
			unsigned data_free = (BUFFER_SIZE + current_rp - current_wp - 1) % BUFFER_SIZE;

			// sanity checks
			if (data_size > data_free)
				return UINT_MAX;
			if (data_size == 0)
				return 0;

			unsigned data_used = 0;

			// first part (up to end)
			unsigned block = std::min(data_size, BUFFER_SIZE - current_wp);
			std::copy_n(&buffer[0], block, &m_buffer[current_wp]);
			data_used += block;
			current_wp = (current_wp + block) % BUFFER_SIZE;

			// second part (from beginning, if wrapped)
			if (data_used < data_size)
			{
				block = data_size - data_used;
				std::copy_n(&buffer[data_used], block, &m_buffer[current_wp]);
				data_used += block;
				current_wp += block;
			}

			m_wp.store(current_wp, std::memory_order_release);
			return data_used;
		}

		unsigned read(uint8_t* buffer, unsigned data_size, bool peek)
		{
			unsigned current_wp = m_wp.load(std::memory_order_acquire);
			unsigned current_rp = m_rp.load(std::memory_order_relaxed);

			// calculate available data
			unsigned data_avail = (BUFFER_SIZE + current_wp - current_rp) % BUFFER_SIZE;

			// sanity checks
			if (data_size > data_avail)
				return UINT_MAX;
			if (data_size == 0)
				return 0;

			unsigned data_used = 0;

			// first part (up to end)
			unsigned block = std::min(data_size, BUFFER_SIZE - current_rp);
			std::copy_n(&m_buffer[current_rp], block, &buffer[0]);
			data_used += block;
			current_rp = (current_rp + data_used) % BUFFER_SIZE;

			// second part (from beginning, if wrapped)
			if (data_used < data_size)
			{
				block = data_size - data_used;
				std::copy_n(&m_buffer[current_rp], block, &buffer[data_used]);
				data_used += block;
				current_rp += block;
			}
			if (!peek)
			{
				m_rp.store(current_rp, std::memory_order_release);
			}
			return data_used;
		}

		void consume(unsigned data_size)
		{
			unsigned current_wp = m_wp.load(std::memory_order_acquire);
			unsigned current_rp = m_rp.load(std::memory_order_relaxed);

			//  available data
			unsigned data_avail = (BUFFER_SIZE + current_wp - current_rp) % BUFFER_SIZE;

			// sanity check
			if (data_size > data_avail)
				data_size = data_avail;

			current_rp = (current_rp + data_size) % BUFFER_SIZE;
			m_rp.store(current_rp, std::memory_order_release);
		}

		unsigned used()
		{
			unsigned current_wp = m_wp.load(std::memory_order_acquire);
			unsigned current_rp = m_rp.load(std::memory_order_acquire);
			return (BUFFER_SIZE + current_wp - current_rp) % BUFFER_SIZE;
		}

		unsigned free()
		{
			unsigned current_wp = m_wp.load(std::memory_order_acquire);
			unsigned current_rp = m_rp.load(std::memory_order_acquire);
			return (BUFFER_SIZE + current_rp - current_wp - 1 + BUFFER_SIZE) % BUFFER_SIZE;
		}

		// producer side: where the next byte will be written
		unsigned write_position() const
		{
			return m_wp.load(std::memory_order_relaxed);
		}

		// consumer side: drop what was written before a write_position() taken by the producer, unless it was read already
		void discard_to(unsigned position)
		{
			unsigned const current_wp = m_wp.load(std::memory_order_acquire);
			unsigned const current_rp = m_rp.load(std::memory_order_relaxed);
			unsigned const data_avail = (BUFFER_SIZE + current_wp - current_rp) % BUFFER_SIZE;
			if (((BUFFER_SIZE + position - current_rp) % BUFFER_SIZE) <= data_avail)
				m_rp.store(position, std::memory_order_release);
		}

	private:
		static constexpr unsigned BUFFER_SIZE = 0x80000;
		std::atomic<unsigned> m_wp;
		std::atomic<unsigned> m_rp;
		std::array<uint8_t, BUFFER_SIZE> m_buffer;
	};

	void start_accept()
	{
		if (m_stopping)
			return;

		std::error_code err;
		m_acceptor.open(m_localaddr->protocol(), err);
		m_acceptor.set_option(asio::ip::tcp::acceptor::reuse_address(true));
		if (!err)
		{
			m_acceptor.bind(*m_localaddr, err);
			if (!err)
			{
				m_acceptor.listen(1, err);
				if (!err)
				{
					osd_printf_verbose("k056230: RX listen on %s\n", *m_localaddr);
					m_acceptor.async_accept(
							[this] (std::error_code const &err, asio::ip::tcp::socket sock)
							{
								if (err)
								{
									if (err == asio::error::operation_aborted)
										return; // closed on purpose (reset, stop): whoever closed it listens again
									LOG("RX error accepting - %d %s\n", err.value(), err.message());
									std::error_code e;
									m_acceptor.close(e);
									m_state_rx.store(0);
									start_accept();
								}
								else
								{
									LOG("RX connection from %s\n", sock.remote_endpoint());
									std::error_code e;
									m_acceptor.close(e);
									m_sock_rx = std::move(sock);
									m_sock_rx.set_option(asio::socket_base::keep_alive(true));
									m_state_rx.store(2);
									start_receive_rx();
								}
							});
					m_state_rx.store(1);
				}
			}
		}
		if (err)
		{
			LOG("RX failed - %d %s\n", err.value(), err.message());
		}
	}

	void start_connect()
	{
		if (m_stopping)
			return;

		std::error_code err;
		if (m_sock_tx.is_open())
			m_sock_tx.close(err);
		m_sock_tx.open(m_remoteaddr->protocol(), err);
		if (!err)
		{
			m_sock_tx.set_option(asio::ip::tcp::no_delay(true));
			m_sock_tx.set_option(asio::socket_base::keep_alive(true));
			osd_printf_verbose("k056230: TX connecting to %s\n", *m_remoteaddr);
			m_timeout_tx.expires_after(std::chrono::seconds(10));
			m_timeout_tx.async_wait(
					[this] (std::error_code const &err)
					{
						if (!err && m_state_tx.load() == 1)
						{
							osd_printf_verbose("k056230: TX connect timed out\n");
							std::error_code e;
							m_sock_tx.close(e);
							m_state_tx.store(0);
							start_connect();
						}
					});
			m_sock_tx.async_connect(
					*m_remoteaddr,
					[this] (std::error_code const &err)
					{
						if (err == asio::error::operation_aborted)
							return; // closed on purpose (time-out, reset, stop): whoever closed it connects again
						m_timeout_tx.cancel();
						if (err)
						{
							osd_printf_verbose("k056230: TX connect error - %d %s\n", err.value(), err.message());
							std::error_code e;
							m_sock_tx.close(e);
							m_state_tx.store(0);
							start_connect();
						}
						else
						{
							LOG("TX connection established\n");
							m_state_tx.store(2);
							if (m_fifo_tx.used() && !m_sending.exchange(true))
								start_send_tx();
						}
					});
			m_state_tx.store(1);
		}
	}

	void start_send_tx()
	{
		if (m_stopping || (m_state_tx.load() != 2))
		{
			// not connected: the connection handler starts sending again
			m_sending.store(false);
			return;
		}

		unsigned const pending = m_fifo_tx.used();
		if (!pending)
		{
			// nothing left: stop, unless the emulation thread queued data while it still saw us sending
			m_sending.store(false);
			if (m_fifo_tx.used() && !m_sending.exchange(true))
				start_send_tx();
			return;
		}

		unsigned used = m_fifo_tx.read(&m_buffer_tx[0], std::min<unsigned>(pending, m_buffer_tx.size()), true);
		m_sock_tx.async_write_some(
				asio::buffer(&m_buffer_tx[0], used),
				[this] (std::error_code const &err, std::size_t length)
				{
					m_fifo_tx.consume(length);
					if (err)
					{
						m_fifo_tx.consume(m_fifo_tx.used()); // this thread is the reader of the TX fifo
						m_sending.store(false);
						if (err == asio::error::operation_aborted)
							return; // closed on purpose (time-out, reset, stop): whoever closed it connects again
						LOG("TX connection error: %s\n", err.message().c_str());
						std::error_code e;
						m_sock_tx.close(e);
						m_state_tx.store(0);
						start_connect();
					}
					else
					{
						start_send_tx();
					}
				});
	}

	void start_receive_rx()
	{
		if (m_stopping)
			return;

		m_sock_rx.async_read_some(
				asio::buffer(m_buffer_rx),
				[this] (std::error_code const &err, std::size_t length)
				{
					if (err || !length)
					{
						if (err == asio::error::operation_aborted)
							return; // closed on purpose (reset, stop): whoever closed it listens again
						if (err)
							LOG("RX connection error: %s\n", err.message());
						else
							LOG("RX connection lost\n");
						std::error_code e;
						m_sock_rx.close(e);
						m_state_rx.store(0);
						m_rx_discard.store(m_fifo_rx.write_position(), std::memory_order_release);
						start_accept();
					}
					else
					{
						if (UINT_MAX == m_fifo_rx.write(&m_buffer_rx[0], length))
						{
							LOG("RX buffer overflow\n");
							std::error_code e;
							m_sock_rx.close(e);
							m_state_rx.store(0);
							m_rx_discard.store(m_fifo_rx.write_position(), std::memory_order_release);
							start_accept();
							return;
						}
						start_receive_rx();
					}
				});
	}

public:
	// used by LOG(), so it has to be accessible from outside
	template <typename Format, typename... Params>
	void logerror(Format &&fmt, Params &&... args) const
	{
		util::stream_format(
				std::cerr,
				"[%s] %s",
				m_device.tag(),
				util::string_format(std::forward<Format>(fmt), std::forward<Params>(args)...));
	}

private:

	k056230_device &m_device;
	std::thread m_thread;
	asio::io_context m_ioctx;
	asio::executor_work_guard<asio::io_context::executor_type> m_work_guard{m_ioctx.get_executor()};
	std::optional<asio::ip::tcp::endpoint> m_localaddr;
	std::optional<asio::ip::tcp::endpoint> m_remoteaddr;
	asio::ip::tcp::acceptor m_acceptor;
	asio::ip::tcp::socket m_sock_rx;
	asio::ip::tcp::socket m_sock_tx;
	asio::steady_timer m_timeout_tx;
	bool m_stopping;
	std::atomic_uint m_state_rx;
	std::atomic_uint m_state_tx;
	std::atomic_bool m_sending;     // a write is in flight or posted on the network thread
	std::atomic_uint m_rx_discard;  // RX fifo write position of a lost connection, UINT_MAX if none
	fifo m_fifo_rx;
	fifo m_fifo_tx;
	std::array<uint8_t, 0x400> m_buffer_rx;
	std::array<uint8_t, 0x400> m_buffer_tx;
};

DEFINE_DEVICE_TYPE(K056230, k056230_device, "k056230", "Konami 056230 LANC")
DEFINE_DEVICE_TYPE(K056230_VIPER, k056230_viper_device, "k056230_viper", "Konami Viper LANC")

k056230_device::k056230_device(const machine_config &mconfig, device_type type, const char *tag, device_t *owner, u32 clock)
	: device_t(mconfig, type, tag, owner, clock),
	m_ram(*this, "lanc_ram", 0x2000U, ENDIANNESS_BIG),
	m_irq_cb(*this),
	m_peer(*this, finder_base::DUMMY_TAG)
{
}

k056230_device::k056230_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: k056230_device(mconfig, K056230, tag, owner, clock)
{
}

void k056230_device::device_start()
{
	m_tick_timer = timer_alloc(FUNC(k056230_device::tick_timer_callback), this);
	m_tick_timer->adjust(attotime::never);

	if (!m_peer)
	{
		auto ctx = std::make_unique<context>(*this);
		m_context = std::move(ctx);
		m_context->start();
	}

	// state saving
	save_item(NAME(m_irq_enable));
	save_item(NAME(m_irq_state));
	save_item(NAME(m_status));

	save_item(NAME(m_linkenable));
	save_item(NAME(m_linkmaster));
	save_item(NAME(m_linkid));
	save_item(NAME(m_linkidm));
	save_item(NAME(m_linksize));
	save_item(NAME(m_txmode));
}

void k056230_device::device_reset()
{
	m_irq_enable = false;
	m_irq_state = CLEAR_LINE;
	m_status = 0;

	std::fill(std::begin(m_buffer), std::end(m_buffer), 0);

	auto const &opts = mconfig().options();
	if (m_context)
		m_context->reset(opts.comm_localhost(), opts.comm_localport(), opts.comm_remotehost(), opts.comm_remoteport());
	m_peer_rx.clear();

	m_linkenable = false;
	m_linkmaster = false;
	m_linkid = 0;
	m_linkidm = 0;
	m_linksize = 0;
	m_txmode = 0;

	m_tick_timer->adjust(attotime::from_hz(800), 0, attotime::from_hz(800));
}


void k056230_device::device_stop()
{
	m_tick_timer->adjust(attotime::never);

	if (m_context)
	{
		m_context->stop();
		m_context.reset();
	}
}

void k056230_device::regs_map(address_map &map)
{
	map(0x00, 0x00).lrw8(
		NAME([this] (offs_t offset) {
			/*
			status register bits:
			    2,1,0 = TID, transmit status
			    3     = RXD
			    4     = INTST-, 0 when INT
			    5     = RUNST, 1 when comms active
			    7,6   = unused
			*/
			u8 data = 0x08 | m_status;
			if (!machine().side_effects_disabled())
				LOGMASKED(LOG_REG_READS, "%s: Status Register read %02x\n", machine().describe_context(), data);
			return data;
		}),
		NAME([this] (offs_t offset, u8 data) {
			/*
			mode register bits:
			    2,1,0 = ID  - 0 to 7
			    4,3   = IDM - 0, 1, 3 valid, 2 invalid
			    5     = M/S - 1 means MASTER
			    6     = TXD
			    7     = TXM - 1 means TX line will be whatever TXD is set to. (not implemented)
			*/
			LOGMASKED(LOG_REG_WRITES, "%s: Mode Register write %02x\n", machine().describe_context(), data);
			set_mode(data);
		})
	),
	map(0x01, 0x01).lrw8(
		NAME([this] (offs_t offset) {
			/*
			crc error register bits:
			    each bit signals a receive error from the corrosponding main-id (bit 0 = id 0 etc.)
			*/
			const u8 res = 0x00;
			if (!machine().side_effects_disabled())
				LOGMASKED(LOG_REG_READS, "%s: CRC Error Register read %02x\n", machine().describe_context(), res);
			return res;
		}),
		NAME([this] (offs_t offset, u8 data) {
			/*
			control register bits:
			    0   = START
			    1   = INTPR - 1 enables int
			    2   = CRCR - 1 enables crc error register
			    4,3 = SIZE - 0 32byte, 1 64 byte, 2 128 byte, 3, 256 byte
			    5   = SLEEP- - 0 means disabled, 1 means enabled?
			    6   = H/S - comm speed - 0 = clk / 16, 1 = clk / 8
			    7   = unused
			*/
			LOGMASKED(LOG_REG_WRITES, "%s: Control Register write %02x\n", machine().describe_context(), data);
			set_ctrl(data);
		})
	);
	map(0x02, 0x02).lw8(
		NAME([this] (offs_t offset, u8 data) {
			/*
			sub-id register bits:
			    1,0     = SID, sub-id
			    3,2     = MSID, master sub-id
			    7,6,5,4 = unused
			*/
			LOGMASKED(LOG_REG_WRITES, "%s: regs_w: Sub ID Register = %02x\n", machine().describe_context(), data);
		})
	);
}

u8 k056230_device::ram_r(offs_t offset)
{
	const auto lanc_ram = (u8*)m_ram.target();
	u8 data = lanc_ram[offset & 0x1fff];
	if (!machine().side_effects_disabled())
		LOGMASKED(LOG_RAM_READS, "%s: Network RAM read [%04x (%04x)]: %02x\n", machine().describe_context(), offset, offset & 0x1fff, data);
	return data;
}

void k056230_device::ram_w(offs_t offset, u8 data)
{
	const auto lanc_ram = (u8*)m_ram.target();
	LOGMASKED(LOG_RAM_WRITES, "%s: Network RAM write [%04x (%04x)] = %02x\n", machine().describe_context(), offset, offset & 0x1fff, data);
	lanc_ram[offset & 0x1fff] = data;
}

void k056230_device::set_irq(int state)
{
	if (state != m_irq_state)
	{
		if (state == CLEAR_LINE)
			m_status |= 0x10;
		else
			m_status &= 0xef;

		m_irq_state = state;

		if (m_irq_enable)
			m_irq_cb(m_irq_state);
	}
}

void k056230_device::set_mode(u8 data)
{
	m_linkid = data & 0x07;
	m_linkidm = (data & 0x18) >> 3;
	if (m_linkidm == 2)
		logerror("set_mode: %02x invalid IDM selected\n", data);
	m_linkmaster = bool(BIT(data, 5));
	// ignore bit 6 (TXD) for now
	if (data & 0x80)
		logerror("set_mode: %02x manual tx/rx mode NOT implemented\n", data);
}

void k056230_device::set_ctrl(u8 data)
{
	bool start = bool(BIT(data, 0));
	if (!bool(BIT(data, 1)))
	{
		set_irq(CLEAR_LINE);
	}
	m_irq_enable = bool(BIT(data, 1));
	// ignore bit 2 (CRCR) for now
	m_linksize = (data & 0x18) >> 3;
	m_linkenable = bool(BIT(data, 5));
	// ignore bit 6 (H/S) for now
	// ignore bit 7 (unused)

	if (m_linkenable)
	{
		if (m_linkid == 0x00)
		{
			if (start)
			{
				// master (start)
				m_txmode = 0x01;
				m_status |= 0x20;
			}
			else
			{
				// master (stop)
				m_txmode = 0x02;
				m_status &= 0xdf;
			}
		}
		else
		{
			// slave
			m_txmode = 0x03;
			m_status |= 0x20;
		}
	} else {
		// (disabled)
		m_status &= 0xdf;
		m_txmode = 0x00;
	}
}

TIMER_CALLBACK_MEMBER(k056230_device::tick_timer_callback)
{
	comm_tick();
}

void k056230_device::comm_tick()
{
	if (!m_context && !m_peer)
		return;

	if (m_context)
		m_context->check_sockets();

	if (m_linkenable)
	{
		// if both sockets are there check ring
		if (link_connected())
		{
			unsigned frame_size = 1 << (5 + m_linksize);
			unsigned data_size = frame_size + 1;

			bool raise_irq = (m_irq_state == ASSERT_LINE);

			if (m_txmode >= 0x00)
			{
				// try to read one message
				unsigned recv = read_frame(data_size);
				while (recv > 0)
				{
					// check if valid id
					u8 idx = m_buffer[0];

					if (idx <= 0x07)
					{
						// if not own message
						if ((idx | m_linkidm) != (m_linkid | m_linkidm))
						{
							// save message to ram
							unsigned frame_start = idx * 0x0100;

							const auto lanc_ram = (u8*)m_ram.target();
							std::copy_n(&m_buffer[1], frame_size, &lanc_ram[frame_start]);

							// forward message to other nodes
							send_frame(data_size);
						}

						if (idx == 0)
							m_txmode &= 0xfd;
					}

					// try to read another message
					recv = read_frame(data_size);
				}
			}

			if (m_txmode == 0x01)
			{
				// send local data to network
				for (unsigned j = 0; j <= m_linkidm; j++)
				{
					comm_send(m_linkid + j, frame_size, data_size);
				}

				// disable transmission
				m_txmode = 0x02;

				raise_irq = true;
			}

			// raise irq
			if (raise_irq)
			{
				set_irq(ASSERT_LINE);
			}
		}
	}
}

void k056230_device::comm_send(u8 idx, unsigned frame_size, unsigned data_size)
{
	unsigned frame_start = idx * 0x100;

	m_buffer[0] = idx;
	const auto lanc_ram = (u8*)m_ram.target();
	std::copy_n(&lanc_ram[frame_start], frame_size, &m_buffer[1]);

	send_frame(data_size);
}

unsigned k056230_device::read_frame(unsigned data_size)
{
	if (m_peer)
		return link_receive(&m_buffer[0], data_size) ? data_size : 0;

	unsigned bytes_read = m_context->receive(&m_buffer[0], data_size);
	if (bytes_read == UINT_MAX)
	{
		// error case, do nothing
		return 0;
	}
	return bytes_read;
}

void k056230_device::send_frame(unsigned data_size)
{
	if (m_peer)
	{
		link_send(&m_buffer[0], data_size);
		return;
	}

	unsigned bytes_sent = m_context->send(&m_buffer[0], data_size);
	if (bytes_sent == UINT_MAX)
	{
		// error case, do nothing
	}
}


bool k056230_device::link_connected()
{
	if (m_peer)
		return true;
	return m_context->connected();
}

bool k056230_device::link_receive(u8 *buffer, unsigned size)
{
	if (m_peer)
	{
		if (m_peer_rx.size() < size)
			return false;
		std::copy_n(m_peer_rx.begin(), size, buffer);
		m_peer_rx.erase(m_peer_rx.begin(), m_peer_rx.begin() + size);
		return true;
	}
	unsigned const bytes_read = m_context->receive(buffer, size);
	return (bytes_read != UINT_MAX) && (bytes_read == size);
}

void k056230_device::link_send(u8 *buffer, unsigned size)
{
	if (m_peer)
	{
		m_peer->m_peer_rx.insert(m_peer->m_peer_rx.end(), buffer, buffer + size);
		return;
	}
	m_context->send(buffer, size);
}


/****************************************
 *
 * konami/viper.cpp superset overrides
 *
 ***************************************/

/*
    The Viper LANC is a ring of up to 8 nodes sharing 8 slots of
    payload_size() bytes in the LANC RAM. Register 0 holds the mask of the
    slots this node owns. Writing the control register with bit 3 set
    sends them around the ring; every node copies the slots it does not own
    into its RAM, sets their bits in the received mask and raises an IRQ
    (status bit 4) until the control register is written with bit 1 clear.
    A node's own slots coming back around the ring complete its send.

    World Combat (two boards, 4 players) owns slot 0 or 1, writes its slot
    and starts a send every time it has handled a received one, and kicks
    the ring with control 0x6f when nothing arrived for about a second.

    Received frames wait while control bit 5 (link enable) is clear. The
    link uses the -comm_* options; frames are 2 header bytes (slot and
    payload size code) followed by MAX_PAYLOAD bytes. Without a peer the
    default options connect a node to itself.

    TODO: status bits other than 4, register 4, the CRC/timing of the real
    link, and a send is assumed to take one link tick.
*/

k056230_viper_device::k056230_viper_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: k056230_device(mconfig, K056230_VIPER, tag, owner, clock)
{
}

void k056230_viper_device::device_start()
{
	k056230_device::device_start();

	m_link_timer = timer_alloc(FUNC(k056230_viper_device::link_tick), this);

	save_item(NAME(m_mode));
	save_item(NAME(m_control));
	save_item(NAME(m_irq_on));
	save_item(NAME(m_received));
	save_item(NAME(m_pending));
	save_item(NAME(m_send));
}

void k056230_viper_device::device_reset()
{
	k056230_device::device_reset();
	m_mode = 0;
	m_control = 0;
	m_irq_on = 0;
	m_received = 0;
	m_pending = false;
	m_send = false;
	m_link_timer->adjust(attotime::from_msec(2), 0, attotime::from_msec(2));
}

void k056230_viper_device::update_irq()
{
	int const state = (m_pending && m_irq_on) ? ASSERT_LINE : CLEAR_LINE;
	if (state != m_irq_state)
	{
		m_irq_state = state;
		m_irq_cb(state);
	}
}

void k056230_viper_device::receive_frame(u8 slot)
{
	m_received |= 1 << slot;
	m_pending = true;
}

TIMER_CALLBACK_MEMBER(k056230_viper_device::link_tick)
{
	u8 *const lanc_ram = &m_ram[0];

	// frames from the ring: copy the slots of other nodes and pass them on
	// (they wait while the link is off, e.g. during the LANC RAM test at boot)
	while (BIT(m_control, 5) && link_receive(m_frame, sizeof(m_frame)))
	{
		u8 const slot = m_frame[0];
		unsigned const size = 16U << (m_frame[1] & 7);
		if ((slot > 7) || (size > MAX_PAYLOAD))
			continue;
		if (!BIT(m_mode, slot))
		{
			std::copy_n(&m_frame[2], size, &lanc_ram[(slot * size) & 0x1fff]);
			link_send(m_frame, sizeof(m_frame));
		}
		receive_frame(slot);
	}

	// send this node's slots
	if (m_send)
	{
		m_send = false;
		unsigned const size = payload_size();
		bool const connected = link_connected();
		for (int slot = 0; slot < 8; slot++)
		{
			if (!BIT(m_mode, slot))
				continue;
			if (!connected || (size > MAX_PAYLOAD))
			{
				// nobody else on the ring
				receive_frame(slot);
				continue;
			}
			m_frame[0] = slot;
			m_frame[1] = (m_control >> 4) & 7;
			std::copy_n(&lanc_ram[(slot * size) & 0x1fff], size, &m_frame[2]);
			std::fill(&m_frame[2 + size], std::end(m_frame), 0);
			link_send(m_frame, sizeof(m_frame));
		}
	}

	update_irq();
}

void k056230_viper_device::regs_map(address_map &map)
{
	map(0x00, 0x00).lw8(
		NAME([this] (offs_t offset, u8 data) {
			LOGMASKED(LOG_REG_WRITES, "%s: mode_w (owned slots) = %02x\n", machine().describe_context(), data);
			m_mode = data;
		})
	);
	map(0x01, 0x01).lw8(
		NAME([this] (offs_t offset, u8 data) {
			// bit 0 = start (ring kick), bit 1 = keep IRQ (0 acknowledges it), bit 3 = send,
			// bits 4-6 = payload size (16 << n bytes)
			LOGMASKED(LOG_REG_WRITES, "%s: control_w: %02x\n", machine().describe_context(), data);
			m_control = data;
			if (!BIT(data, 1))
				m_pending = false;
			if (BIT(data, 3))
				m_send = true;
			update_irq();
		})
	);
	map(0x02, 0x02).lr8(
		NAME([this] (offs_t offset) {
			u8 const data = m_pending ? 0x10 : 0x00;
			if (!machine().side_effects_disabled())
				LOGMASKED(LOG_REG_READS, "%s: status_r: %02x\n", machine().describe_context(), data);
			return data;
		})
	);
	map(0x03, 0x03).lr8(
		NAME([this] (offs_t offset) {
			// slots not received since the last read
			u8 const data = ~m_received;
			if (!machine().side_effects_disabled())
			{
				LOGMASKED(LOG_REG_READS, "%s: missing_r: %02x\n", machine().describe_context(), data);
				m_received = 0;
			}
			return data;
		})
	);
	map(0x04, 0x04).lr8(
		NAME([this] (offs_t offset) {
			if (!machine().side_effects_disabled())
				LOGMASKED(LOG_UNKNOWNS, "%s: unk4_r\n", machine().describe_context());
			return 0;
		})
	);
	map(0x03, 0x04).lw8(
		NAME([this] (offs_t offset, u8 data) {
			LOGMASKED(LOG_UNKNOWNS, "%s: unk%d_w %02x\n", machine().describe_context(), offset + 3, data);
		})
	);
	map(0x05, 0x05).lw8(
		NAME([this] (offs_t offset, u8 data) {
			LOGMASKED(LOG_REG_WRITES, "%s: irq enable: %02x\n", machine().describe_context(), data);
			m_irq_on = data & 1;
			update_irq();
		})
	);
}
