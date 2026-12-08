/* This program is intended to exercise a situation where sync interfaces
 * are initialized, but not used.
 *
 * Prior to the fix to issue #244, this yielded lockups.
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <libbladeRF.h>

static void *unused_callback(struct bladerf *dev, struct bladerf_stream *stream,
                             struct bladerf_metadata *meta, void *samples,
                             size_t num_samples, void *user_data)
{
    return BLADERF_STREAM_SHUTDOWN;
}

int main(int argc, char *argv[])
{
    struct bladerf *dev;
    struct bladerf_stream *stream = NULL;
    void **buffers = NULL;
    int status;

    status = bladerf_open(&dev, NULL);
    if (status != 0) {
        fprintf(stderr, "Failed to open device: %s\n",
                bladerf_strerror(status));
        return EXIT_FAILURE;
    }

    if (argc > 1 && strcmp(argv[1], "--invalid-formats") == 0) {
        if (strcmp(bladerf_get_board_name(dev), "bladerf1") == 0) {
            const bladerf_format formats[] = {
                BLADERF_FORMAT_SC8_Q7, BLADERF_FORMAT_SC8_Q7_META
            };
            for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
                status = bladerf_sync_config(dev, BLADERF_RX_X1, formats[i],
                                             64, 16384, 16, 3500);
                if (status != BLADERF_ERR_UNSUPPORTED) {
                    fprintf(stderr, "Unexpected SC8 sync status: %d\n", status);
                    status = EXIT_FAILURE;
                    goto out;
                }
                status = bladerf_init_stream(&stream, dev, unused_callback,
                                             &buffers, 64,
                                             formats[i], 16384, 16, NULL);
                if (status != BLADERF_ERR_UNSUPPORTED) {
                    fprintf(stderr, "Unexpected SC8 async status: %d\n", status);
                    status = EXIT_FAILURE;
                    goto out;
                }
            }
        }

        status = bladerf_init_stream(&stream, dev, unused_callback, &buffers, 64,
                                     BLADERF_FORMAT_SC16_Q11_PACKED, 16384, 16,
                                     NULL);
        if (status != BLADERF_ERR_UNSUPPORTED) {
            fprintf(stderr, "Unexpected packed async status: %d\n", status);
            status = EXIT_FAILURE;
            goto out;
        }

    }

    status = bladerf_sync_config(dev, BLADERF_MODULE_RX,
                                 BLADERF_FORMAT_SC16_Q11,
                                 64, 16384, 16, 3500);

    if (status != 0) {
        fprintf(stderr, "Failed to init RX: %s", bladerf_strerror(status));
        status = EXIT_FAILURE;
        goto out;
    }

    status = bladerf_sync_config(dev, BLADERF_MODULE_TX,
                                 BLADERF_FORMAT_SC16_Q11,
                                 64, 16384, 16, 3500);

    if (status != 0) {
        fprintf(stderr, "Failed to init TX: %s\n", bladerf_strerror(status));
        status = EXIT_FAILURE;
        goto out;
    }

out:
    bladerf_close(dev);
    return status;
}
