#ifndef FIRMWARE_FIXTURE_H
#define FIRMWARE_FIXTURE_H

#include <QByteArray>

/* Reader firmware images and Intel HEX files for the firmware updater's tests. */

/** @brief One Intel HEX record with its checksum. */
inline QByteArray hex_record(int type, quint16 address, const QByteArray& data)
{
    QByteArray bytes;
    bytes.append(char(data.size()));
    bytes.append(char(address >> 8));
    bytes.append(char(address & 0xff));
    bytes.append(char(type));
    bytes.append(data);
    quint8 sum = 0;
    for (const char byte : bytes) sum = quint8(sum + quint8(byte));
    bytes.append(char(quint8(0x100 - sum)));
    return ":" + bytes.toHex().toUpper() + "\n";
}

/** @brief An image that looks like reader firmware: JMP vectors, an identity and two blank pages. */
inline QByteArray firmware_image(const char* version, int size = 7232)
{
    QByteArray image(size, '\0');
    for (int i = 0; i < size; ++i) image[i] = char((i * 7 + (i >> 7)) & 0xff);
    for (int i = 0; i < 0x98 && i + 3 < size; i += 4) { image[i] = '\x0c'; image[i + 1] = '\x94'; }
    if (size > 0x1100) image.replace(0x1000, 256, QByteArray(256, '\xff')); // pages 32 and 33 stay erased
    const QByteArray identity = QByteArray("GBCR-AVR-V") + version + '\0';
    image.replace(0x200, identity.size(), identity);
    return image;
}

/** @brief The image as Intel HEX, 16 bytes a record, the way avr-objcopy writes it. */
inline QByteArray intel_hex(const QByteArray& image, bool end = true)
{
    QByteArray text;
    for (qsizetype at = 0; at < image.size(); at += 16)
        text += hex_record(0, quint16(at), image.mid(at, 16));
    if (end) text += hex_record(1, 0, {});
    return text;
}

#endif
