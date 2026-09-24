/*
 * aud_encoder：AAC 封装与多路 PCM 交织工具。
 * Opus 编解码在 aud_ns_recoder 内直接调用 libopus；本文件主要服务 AAC 场景。
 */
#include "aud_encoder.h"

/* 将 mic/ns 两路 PCM 按通道数交织为编码器输入 */
uint8_t* data_interweave(int16_t * mic, int16_t* ns, int16_t *cross, int16_t adc_ch, int16_t n, int16_t step)
{
    int16_t *p1 = mic;
    int16_t *p2 = ns;
    uint8_t *ptr = (uint8_t*)cross;

    if ((p1)&&(p2))
    {
        if(adc_ch==1)
        {
            while(n--)
            {
              *cross++=*p1++;
              *cross++=*p2++;
            }
        }
        if(adc_ch==2)
        {
            if(step>1)
            {
                while(n--)
                {
                  *cross++=*p1;
                  p1+=step;
                  *cross++=*p2++;
                }
            }
            else
            {
                while(n--)
                {
                  *cross++=*p1++;
                  *cross++=*p1++;
                  *cross++=*p2++;
                }
            }
        }
        if(adc_ch==3)
        {
            while(n--)
            {
              *cross++=*p1++;
              *cross++=*p1++;
              *cross++=*p1++;
              *cross++=*p2++;
            }
        }
    }
    else
    {
        ptr = (uint8_t*)(p1?p1:p2);
    }
    
    return ptr;
}

HANDLE_AACENCODER aac_encoder_init(int channels, int sample_rate, int bitrate)
{
    int aot = 2;
    int afterburner = 0;
    int eld_sbr = 0;
    int vbr = 0;
    uint32_t  encoder_modis = 1;
    CHANNEL_MODE mode;
    HANDLE_AACENCODER handle;

    os_printf("channels: %d, sample_rate: %d, bitrate: %d \n", channels, sample_rate, bitrate);

    switch (channels)
    {
        case 1:
            mode = MODE_1;
            break;
        case 2:
            mode = MODE_2;
            break;
        case 3:
            mode = MODE_1_2;
            break;
        case 4:
            mode = MODE_1_2_1;
            break;
        case 5:
            mode = MODE_1_2_2;
            break;
        case 6:
            mode = MODE_1_2_2_1;
            break;
        default:
            os_printf("Unsupported channels: %d\n", channels);
            return NULL;
    }

    if (aacEncOpen(&handle, encoder_modis, channels) != AACENC_OK)
    {
        os_printf("open encoder fail\n");
        return NULL;
    }
    if (aacEncoder_SetParam(handle, AACENC_AOT, aot) != AACENC_OK)
    {
        os_printf("set the AOT fail\n");
        goto fail;
    }
    if (aot == 39 && eld_sbr)
    {
        if (aacEncoder_SetParam(handle, AACENC_SBR_MODE, 0) != AACENC_OK)
        {
            os_printf("set SBR mode for ELD fail\n");
            goto fail;
        }
    }
    if (aacEncoder_SetParam(handle, AACENC_SAMPLERATE, sample_rate) != AACENC_OK)
    {
        os_printf("set the sample rate fail\n");
        goto fail;
    }
    if (aacEncoder_SetParam(handle, AACENC_CHANNELMODE, mode) != AACENC_OK)
    {
        os_printf("set the channel mode fail\n");
        goto fail;
    }
    if (aacEncoder_SetParam(handle, AACENC_CHANNELORDER, 1) != AACENC_OK)
    {
        os_printf("set the wav channel order fail\n");
        goto fail;
    }
    if (vbr)
    {
        if (aacEncoder_SetParam(handle, AACENC_BITRATEMODE, vbr) != AACENC_OK)
        {
            os_printf("set the VBR bitrate mode fail\n");
            goto fail;
        }
    }
    else
    {
        if (aacEncoder_SetParam(handle, AACENC_BITRATE, bitrate) != AACENC_OK)
        {
            os_printf("set the bitrate fail\n");
            goto fail;
        }
    }
    if (aacEncoder_SetParam(handle, AACENC_TRANSMUX, TT_MP4_ADTS) != AACENC_OK)
    {
        os_printf("set the ADTS transmux fail\n");
        goto fail;
    }
    if (aacEncoder_SetParam(handle, AACENC_AFTERBURNER, afterburner) != AACENC_OK)
    {
        os_printf("set the afterburner mode fail\n");
        goto fail;
    }

    if (aacEncEncode(handle, NULL, NULL, NULL, NULL) != AACENC_OK)
    {
        os_printf("initialize the encoder\n");
        goto fail;
    }

    return handle;

fail:
    if (handle)
    {
        aacEncClose(&handle);
    }
    return NULL;
}


int aac_encoder_frame_process(HANDLE_AACENCODER aac_handle, int in_bytes, int16_t *data_in, int *out_bytes, uint8_t *data_out)
{
    AACENC_BufDesc in_buf = { 0 }, out_buf = { 0 };
    AACENC_InArgs in_args = { 0 };
    AACENC_OutArgs out_args = { 0 };
    int in_identifier = IN_AUDIO_DATA;
    int out_identifier = OUT_BITSTREAM_DATA;
    int in_size, in_elem_size;
    int out_buf_size, out_elem_size;
    void *in_ptr, *out_ptr;
    int err;

    in_ptr = data_in;
    in_size = in_bytes;
    in_elem_size = 2;
    in_args.numInSamples = in_size <= 0 ? -1 : in_size / 2;
    in_buf.numBufs = 1;
    in_buf.bufs = &in_ptr;
    in_buf.bufferIdentifiers = &in_identifier;
    in_buf.bufSizes = &in_size;
    in_buf.bufElSizes = &in_elem_size;

    out_ptr = data_out;
    out_buf_size = AAC_OUT_BUFF_SIZE;
    out_elem_size = 1;
    out_buf.numBufs = 1;
    out_buf.bufs = &out_ptr;
    out_buf.bufferIdentifiers = &out_identifier;
    out_buf.bufSizes = &out_buf_size;
    out_buf.bufElSizes = &out_elem_size;

    err = aacEncEncode(aac_handle, &in_buf, &out_buf, &in_args, &out_args);

    *out_bytes = out_args.numOutBytes;

    //os_printf("[out_args] numOutBytes: %d, numInSamples: %d, numAncBytes: %d, bitResState: %d \n", out_args.numOutBytes, out_args.numInSamples, out_args.numAncBytes, out_args.bitResState);

    return err;
}

