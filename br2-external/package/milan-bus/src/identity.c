// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// identity.c: is this the fabric that the program was made for?

#include "identity.h"

#include <inttypes.h>
#include <stddef.h>

#include "chi_contract.h"
#include "mbx_wire.h"
#include "report.h"

#define VERSION_MAJOR_SPLIT 3u	// 3: software runs the control protocols, 2: the fabric does (CHI_CONTRACT.md)
#define CONTROL_MHZ 100u	// FCLK0, the window's only clock on this board

#define FIELD(word, name) mbx_field(word, name##_LSB, name##_WIDTH)

static bool name_reads;

static uint32_t read_word(const struct port *port, enum block block, uint32_t offset, const char *name)
{
	if (name_reads)
		report("read %s", name);
	uint32_t value = port->load(block, offset);
	if (name_reads)
		report("  0x%08" PRIx32, value);
	return value;
}

static const char *check_csr(const struct port *port)
{
	uint32_t id = read_word(port, BLOCK_CSR, CHI_CSR_ID_OFFSET, "CSR ID");

	if (id != CHI_CSR_ID_VALUE)
		return refusal("CSR ID is 0x%08" PRIx32 ", not 0x%08x", id, CHI_CSR_ID_VALUE);

	uint32_t major = FIELD(read_word(port, BLOCK_CSR, CHI_CSR_VERSION_OFFSET, "CSR VERSION"),
			       CHI_CSR_VERSION_MAJOR);
	if (major != VERSION_MAJOR_SPLIT)
		return refusal("CSR VERSION has the major %" PRIu32 ", not %u", major, VERSION_MAJOR_SPLIT);
	return NULL;
}

static const char *check_chi(const struct port *port)
{
	uint32_t id = read_word(port, BLOCK_CHI, CHI_REG_ID, "CHI_ID");

	if (FIELD(id, CHI_ID_MAGIC) != CHI_MAGIC)
		return refusal("CHI_ID is 0x%08" PRIx32 ": not the magic 0x%04x", id, CHI_MAGIC);
	if (FIELD(id, CHI_ID_MAJOR) != CHI_MAJOR)
		return refusal("CHI_ID has the major %" PRIu32 ", not %u", FIELD(id, CHI_ID_MAJOR), CHI_MAJOR);

	uint32_t host = read_word(port, BLOCK_CHI, CHI_REG_HOST, "CHI_HOST");
	if (FIELD(host, CHI_HOST_BUS) != CHI_BUS_AXI4_LITE || FIELD(host, CHI_HOST_CPU) != CHI_CPU_ZYNQ_PS ||
	    FIELD(host, CHI_HOST_CTRL_MHZ) != CONTROL_MHZ)
		return refusal("CHI_HOST is 0x%08" PRIx32 ": not AXI4-Lite, Zynq, %u MHz", host, CONTROL_MHZ);
	return NULL;
}

static const char *check_image(const struct port *port, const struct image_identity *wanted)
{
	uint64_t high = read_word(port, BLOCK_CHI, CHI_REG_BUILD_HI, "CHI_BUILD_HI");
	uint64_t image = high << 32 | read_word(port, BLOCK_CHI, CHI_REG_BUILD_LO, "CHI_BUILD_LO");

	if (!image && !wanted->none)
		return refusal("CHI_BUILD is 0: the image has no identity");
	if (image && wanted->none)
		return refusal("CHI_BUILD is %016" PRIx64 ": the image has an identity, name it", image);
	if (!image && name_reads)
		report("the image has no identity, going on as told");
	if (image && image != wanted->value)
		return refusal("CHI_BUILD is %016" PRIx64 ", not %016" PRIx64, image, wanted->value);
	return NULL;
}

static const char *check_block(const struct port *port, unsigned entries, uint32_t ident, enum block block)
{
	const char *name = block_places[block].name;
	uint32_t offset = block_places[block].address - block_places[BLOCK_CSR].address;

	for (unsigned i = 0; i < entries; i++) {
		uint32_t entry = CHI_DIR_BASE + i * CHI_DIR_STRIDE;
		uint32_t word = port->load(BLOCK_CHI, entry + CHI_DIR_REG_BLOCK);

		if (FIELD(word, CHI_DIR_BLOCK_IDENT) != ident)
			continue;
		if (!FIELD(word, CHI_DIR_BLOCK_PRESENT))
			return refusal("CHI_DIR: the image does not carry the block %s", name);
		if (port->load(BLOCK_CHI, entry + CHI_DIR_REG_OFFSET) != offset)
			return refusal("CHI_DIR: the block %s is not at 0x%" PRIx32, name, offset);
		if (port->load(BLOCK_CHI, entry + CHI_DIR_REG_BYTES) != block_places[block].bytes)
			return refusal("CHI_DIR: the block %s has not 0x%" PRIx32 " bytes", name,
				       block_places[block].bytes);
		return NULL;
	}
	return refusal("CHI_DIR has no block %s", name);
}

static const char *check_directory(const struct port *port)
{
	static const uint32_t ident[BLOCKS] = {
		[BLOCK_CSR] = CHI_BLK_CSR_IDENT, [BLOCK_MBX] = CHI_BLK_MBX_IDENT, [BLOCK_CHI] = CHI_BLK_CHI_IDENT,
	};
	uint32_t count = FIELD(read_word(port, BLOCK_CHI, CHI_REG_DIR_COUNT, "CHI_DIR_COUNT"), CHI_DIR_COUNT_COUNT);

	if (count > CHI_DIR_ENTRIES)
		return refusal("CHI_DIR_COUNT is %" PRIu32 ", more than %u", count, CHI_DIR_ENTRIES);
	for (unsigned i = 0; i < BLOCKS; i++) {
		const char *why = check_block(port, count, ident[i], (enum block)i);
		if (why)
			return why;
	}
	return NULL;
}

static const char *check_features(const struct port *port)
{
	uint32_t features = read_word(port, BLOCK_CHI, CHI_REG_FEATURES, "CHI_FEATURES");

	// No optional part is needed. But a processor in the fabric would answer the same frames as we do.
	if (FIELD(features, CHI_FEATURES_ALL_FABRIC))
		return refusal("CHI_FEATURES has ALL_FABRIC: the fabric runs the protocols itself");
	return NULL;
}

const char *identity_check(const struct port *port, const struct image_identity *wanted, bool in_the_log)
{
	const char *why;

	name_reads = in_the_log;
	why = check_csr(port);
	if (!why)
		why = check_chi(port);
	if (!why)
		why = check_image(port, wanted);
	if (!why)
		why = check_directory(port);
	if (!why)
		why = check_features(port);
	return why;
}
