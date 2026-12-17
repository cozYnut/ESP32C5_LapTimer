/* The C5 radio's sample-dump engine owns 0x40820000-0x40840000 while it runs.
 * Fail the link if static code or data ever reach that bank. */
ASSERT(_iram_end <= 0x40820000, "code reaches the radio dump bank")
ASSERT(_data_end <= 0x40820000, "data reaches the radio dump bank")
ASSERT(_bss_end <= 0x40820000, "bss reaches the radio dump bank")
