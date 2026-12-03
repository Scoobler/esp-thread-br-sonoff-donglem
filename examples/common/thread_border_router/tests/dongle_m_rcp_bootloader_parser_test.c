/* Focused host-facing tests for the pure menu-prompt parser. */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dongle_m_rcp_bootloader.h"

static void test_prompt_split_across_reads(void)
{
    static const uint8_t first[] = "Gecko Bootloader v2.04.02\r\n"
                                   "1. upload gbl\r\n"
                                   "2. run\r\n"
                                   "3. ebl info\r\n"
                                   "BL";
    static const uint8_t second[] = {' ', '>', ' ', '\r', '\n', 0x00, 0x03};
    dongle_m_rcp_bootloader_parser_t parser;
    dongle_m_rcp_bootloader_parser_init(&parser);
    assert(!dongle_m_rcp_bootloader_parser_feed(&parser, first, sizeof(first) - 1));
    assert(dongle_m_rcp_bootloader_parser_feed(&parser, second, sizeof(second)));
    assert(parser.prompt_seen);
}

static void test_prompt_requires_complete_text(void)
{
    static const char menu[] = "Gecko Bootloader v2.5\r\n1. upload gbl\r\n";
    dongle_m_rcp_bootloader_parser_t parser;
    dongle_m_rcp_bootloader_parser_init(&parser);
    assert(!dongle_m_rcp_bootloader_parser_feed(&parser, (const uint8_t *)menu, strlen(menu)));
    assert(!dongle_m_rcp_bootloader_parser_feed(&parser, (const uint8_t *)"C", 1));
    assert(!parser.prompt_seen);
}

static void test_invalid_prompt_is_rejected(void)
{
    dongle_m_rcp_bootloader_parser_t parser;
    dongle_m_rcp_bootloader_parser_init(&parser);
    assert(!dongle_m_rcp_bootloader_parser_feed(&parser, (const uint8_t *)"BL ?", 4));
    assert(!dongle_m_rcp_bootloader_parser_feed(&parser, (const uint8_t *)"BL>", 3));
    assert(!parser.prompt_seen);
}

static void test_prompt_stays_ready_after_detection(void)
{
    dongle_m_rcp_bootloader_parser_t parser;
    dongle_m_rcp_bootloader_parser_init(&parser);
    assert(dongle_m_rcp_bootloader_parser_feed(&parser, (const uint8_t *)"BL >", 5));
    assert(dongle_m_rcp_bootloader_parser_feed(&parser, (const uint8_t *)"\r\n", 2));
}

int main(void)
{
    test_prompt_split_across_reads();
    test_prompt_requires_complete_text();
    test_invalid_prompt_is_rejected();
    test_prompt_stays_ready_after_detection();
    return 0;
}
