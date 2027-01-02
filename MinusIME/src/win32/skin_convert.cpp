#include "skin_convert.h"
#include "skin.h"
#include "miniz.h"

#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <format>
#include <optional>
#include <stdexcept>
#include <string_view>

using Microsoft::WRL::ComPtr;

namespace ime::skin
{
namespace
{

void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("invalid skin");
    }
}
} // namespace

Node parseXml(const Bytes& bytes)
{
    Node root;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    ComPtr<IXmlReader> reader;
    require(stream && SUCCEEDED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) &&
            SUCCEEDED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) &&
            SUCCEEDED(reader->SetInput(stream.Get())));
    std::vector<Node*> parents{&root};
    size_t count = 0;
    XmlNodeType type{};
    HRESULT status;
    while ((status = reader->Read(&type)) == S_OK)
    {
        if (type == XmlNodeType_EndElement)
        {
            require(parents.size() > 1);
            parents.pop_back();
        }
        else if (type == XmlNodeType_Element)
        {
            require(++count < 4096 && parents.size() <= 32);
            const wchar_t* local = nullptr;
            require(SUCCEEDED(reader->GetLocalName(&local, nullptr)));
            auto& node = parents.back()->children.emplace_back();
            node.tag = local;
            const bool empty = reader->IsEmptyElement() != FALSE;
            HRESULT attribute = reader->MoveToFirstAttribute();
            for (; attribute == S_OK; attribute = reader->MoveToNextAttribute())
            {
                const wchar_t* key = nullptr;
                const wchar_t* value = nullptr;
                require(SUCCEEDED(reader->GetLocalName(&key, nullptr)));
                const std::wstring savedKey(key);
                require(SUCCEEDED(reader->GetValue(&value, nullptr)));
                node.attributes[savedKey] = value;
            }
            require(attribute == S_FALSE && SUCCEEDED(reader->MoveToElement()));
            if (!empty)
            {
                parents.push_back(&node);
            }
        }
    }
    require(status == S_FALSE && parents.size() == 1 && root.children.size() == 1);
    return std::move(root.children.front());
}

namespace
{
ComPtr<IWICFormatConverter> decodeImage(const Bytes& bytes, IWICImagingFactory* factory, GUID& format, UINT& width,
                                        UINT& height)
{
    require(!bytes.empty() && bytes.size() <= maxImage);
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    require(stream && SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                                 &decoder)));
    require(SUCCEEDED(decoder->GetContainerFormat(&format)) &&
            (format == GUID_ContainerFormatBmp || format == GUID_ContainerFormatPng ||
             format == GUID_ContainerFormatGif || format == GUID_ContainerFormatJpeg));
    ComPtr<IWICBitmapFrameDecode> frame;
    require(SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&width, &height)) && width && height &&
            width <= 2048 && height <= 2048);
    ComPtr<IWICFormatConverter> converter;
    require(SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                            0, WICBitmapPaletteTypeCustom)));
    return converter;
}

void encodePng(IWICImagingFactory* factory, const std::filesystem::path& target, UINT width, UINT height, Bytes& pixels)
{
    ComPtr<IWICStream> output;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> outputFrame;
    require(SUCCEEDED(factory->CreateStream(&output)) &&
            SUCCEEDED(output->InitializeFromFilename(target.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&outputFrame, nullptr)) && SUCCEEDED(outputFrame->Initialize(nullptr)) &&
            SUCCEEDED(outputFrame->SetSize(width, height)));
    auto pixelFormat = GUID_WICPixelFormat32bppBGRA;
    require(SUCCEEDED(outputFrame->SetPixelFormat(&pixelFormat)) && pixelFormat == GUID_WICPixelFormat32bppBGRA &&
            SUCCEEDED(outputFrame->WritePixels(height, width * 4, static_cast<UINT>(pixels.size()), pixels.data())) &&
            SUCCEEDED(outputFrame->Commit()) && SUCCEEDED(encoder->Commit()));
}

SIZE writePng(const Bytes& bytes, View colorKey, IWICImagingFactory* factory, const std::filesystem::path& target,
              int stripFrame = -1)
{
    GUID format{};
    UINT width{}, height{};
    const auto converter = decodeImage(bytes, factory, format, width, height);
    if (stripFrame >= 0)
    {
        require(width % 4 == 0);
        width /= 4;
    }
    const WICRect region{std::max(0, stripFrame) * static_cast<INT>(width), 0, static_cast<INT>(width),
                         static_cast<INT>(height)};
    const UINT stride = width * 4;
    const UINT pixelBytes = stride * height;
    Bytes pixels(pixelBytes);
    require(SUCCEEDED(converter->CopyPixels(&region, stride, pixelBytes, pixels.data())));
    if (format == GUID_ContainerFormatBmp && !colorKey.empty())
    {
        const auto rgb = static_cast<unsigned>(wcstoul(std::wstring(colorKey).c_str(), nullptr, 16));
        for (size_t i = 0; i < pixels.size(); i += 4)
        {
            const unsigned value = pixels[i] | (unsigned(pixels[i + 1]) << 8) | (unsigned(pixels[i + 2]) << 16);
            if (value == rgb)
            {
                pixels[i + 3] = 0;
            }
        }
    }
    encodePng(factory, target, width, height, pixels);
    return {static_cast<LONG>(width), static_cast<LONG>(height)};
}

SIZE writeDucklingPng(const Style& style, IWICImagingFactory* factory, const std::filesystem::path& target)
{
    auto image = ducklingBitmap(style);
    if (!image)
    {
        return writePng(*style.image, style.key, factory, target);
    }
    encodePng(factory, target, image->width, image->height, image->bgra);
    return {image->width, image->height};
}

// WIC reads the default PNG only. Composite APNG source rectangles into one sheet.
std::wstring writeAnimation(const Bytes& bytes, SIZE size, IWICImagingFactory* factory,
                            const std::filesystem::path& target, size_t& budget)
{
    if (bytes.size() < 53 || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n", 8) != 0)
    {
        return {};
    }
    const auto depth = bytes[24];
    const bool indexed = bytes[25] == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8);
    if (!indexed && (bytes[25] != 6 || depth != 8))
    {
        return {};
    }
    const auto read = [](const BYTE* p)
    {
        uint32_t value;
        std::memcpy(&value, p, sizeof(value));
        return std::byteswap(value);
    };
    const UINT w = size.cx, h = size.cy;
    require(w && h && w <= animationSheetLimit && h <= animationSheetLimit);
    const size_t canvasStride = size_t(w) * 4;
    UINT count{}, columns{}, width{}, height{}, delay{}, sequence{}, index{};
    Bytes sheet, frame, canvas;
    std::span<const BYTE> palette, transparency;
    UINT x{}, y{}, frameWidth{}, frameHeight{}, dispose{};
    std::span<const BYTE> chunks(bytes);
    chunks = chunks.subspan(33);
    while (chunks.size() >= 12)
    {
        const UINT length = read(chunks.data());
        require(length <= chunks.size() - 12);
        const std::string_view type(reinterpret_cast<const char*>(chunks.data() + 4), 4);
        const auto* data = chunks.data() + 8;
        if (type == "IDAT" && !count)
        {
            return {};
        }
        require(mz_crc32(0, data - 4, length + 4) == read(data + length));
        if (indexed && type == "PLTE")
        {
            require(palette.empty() && frame.size() <= 33 && length && length % 3 == 0 && length / 3 <= (1u << depth));
            palette = chunks.first(length + 12);
        }
        else if (indexed && type == "tRNS")
        {
            require(!palette.empty() && transparency.empty() && frame.size() <= 33 &&
                    length <= (palette.size() - 12) / 3);
            transparency = chunks.first(length + 12);
        }
        else if (type == "acTL")
        {
            require(!count && length == 8 && !read(data + 4));
            count = read(data);
            require(count >= 2 && count <= maxAnimationFrames);
            columns = std::min(count, animationSheetLimit / w);
            width = columns * w;
            height = ((count + columns - 1) / columns) * h;
            const auto sheetBytes = size_t(width) * height * 4;
            require(height <= animationSheetLimit && sheetBytes <= budget);
            sheet.resize(sheetBytes);
            canvas.resize(canvasStride * h);
        }
        else if (type == "fcTL" || type == "IEND")
        {
            require(columns != 0 && index < count);
            if (!frame.empty())
            {
                constexpr BYTE end[]{0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
                frame.append_range(end);
                GUID format{};
                UINT fw{}, fh{};
                const auto decoder = decodeImage(frame, factory, format, fw, fh);
                const UINT offset = ((index / columns) * h * width + (index % columns) * w) * 4;
                for (size_t row = 0; row < h; ++row)
                {
                    std::memcpy(sheet.data() + offset + row * width * 4, canvas.data() + row * canvasStride,
                                canvasStride);
                }
                const UINT start = offset + (y * width + x) * 4;
                require(fw == frameWidth && fh == frameHeight &&
                        SUCCEEDED(decoder->CopyPixels(nullptr, width * 4, static_cast<UINT>(sheet.size()) - start,
                                                      sheet.data() + start)));
                // PREVIOUS leaves the canvas untouched. NONE keeps the patch and BACKGROUND clears it.
                const size_t patchStride = size_t(fw) * 4;
                for (size_t row = 0; dispose != 2 && row < fh; ++row)
                {
                    auto* patch = canvas.data() + (y + row) * canvasStride + size_t(x) * 4;
                    if (dispose == 0)
                    {
                        std::memcpy(patch, sheet.data() + start + row * width * 4, patchStride);
                    }
                    else
                    {
                        std::memset(patch, 0, patchStride);
                    }
                }
                ++index;
            }
            if (type == "IEND")
            {
                require(length == 0 && count && index == count);
                encodePng(factory, target, width, height, sheet);
                budget -= sheet.size();
                return std::format(L"{},{}", count, delay);
            }
            require(index < count && length == 26 && read(data) == sequence++ && data[24] <= 2 && !data[25]);
            frameWidth = read(data + 4);
            frameHeight = read(data + 8);
            x = read(data + 12);
            y = read(data + 16);
            dispose = data[24];
            require(frameWidth && frameWidth <= w && frameHeight && frameHeight <= h && x <= w - frameWidth &&
                    y <= h - frameHeight && (index || (frameWidth == w && frameHeight == h)));
            const auto timing = read(data + 20);
            const UINT divisor = timing & 0xffff;
            const UINT ms = std::clamp((timing >> 16) * 1000 / (divisor ? divisor : 100), 20u, 60000u);
            require(!delay || ms == delay);
            delay = ms;
            frame.assign(bytes.begin(), bytes.begin() + 33);
            // Each fdAT stream is a PNG of the patch size, not the canvas size.
            std::memcpy(frame.data() + 16, data + 4, 8);
            const auto crc = std::byteswap(static_cast<UINT>(mz_crc32(0, frame.data() + 12, 17)));
            std::memcpy(frame.data() + 29, &crc, 4);
        }
        else if (type == "IDAT" || type == "fdAT")
        {
            require(!frame.empty() && (index ? type == "fdAT" : type == "IDAT"));
            // Indexed APNG frames share the palette and optional alpha table before the first IDAT.
            if (indexed && frame.size() == 33)
            {
                require(!palette.empty());
                frame.append_range(palette);
                frame.append_range(transparency);
            }
            if (!index)
            {
                frame.append_range(chunks.first(length + 12));
            }
            else
            {
                require(length >= 4 && read(data) == sequence++);
                const auto start = frame.size();
                frame.resize(start + length + 8);
                auto* chunk = frame.data() + start;
                const auto n = std::byteswap(length - 4);
                std::memcpy(chunk, &n, 4);
                std::copy_n("IDAT", 4, chunk + 4);
                std::memcpy(chunk + 8, data + 4, length - 4);
                const auto crc = std::byteswap(static_cast<UINT>(mz_crc32(0, chunk + 4, length)));
                std::memcpy(chunk + length + 4, &crc, 4);
            }
        }
        chunks = chunks.subspan(length + 12);
    }
    return {};
}

void outputFile(const std::filesystem::path& file, const char* data, size_t size)
{
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output.write(data, static_cast<std::streamsize>(size));
    output.close();
    require(static_cast<bool>(output));
}

void convert(const std::filesystem::path& source, const std::filesystem::path& folder)
{
    const auto entries = readArchive(source);
    const auto extension = lower(source.extension().native());
    auto skin = parseSkin(entries, extension);
    if (skin.name.empty())
    {
        skin.name = source.stem().native();
    }
    ComPtr<IWICImagingFactory> factory;
    require(
        SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    for (size_t i = 0; i < skin.duckling.size(); ++i)
    {
        if (skin.duckling[i] && !skin.duckling[i]->empty())
        {
            Style asset;
            asset.image = skin.duckling[i];
            writeDucklingPng(asset, factory.Get(), folder / (std::wstring(ducklingAssets[i]) + L".png"));
        }
    }
    for (size_t i = 0; i < names.size(); ++i)
    {
        auto& style = skin.windows[i];
        size_t budget = maxImage;
        const auto saveAnimation = [&](const Bytes& image, SIZE size, View key)
        {
            const auto target = folder / std::format(L"{}-{}.png", names[i], key);
            try
            {
                return writeAnimation(image, size, factory.Get(), target, budget);
            }
            catch (const std::runtime_error&)
            {
                DeleteFileW(target.c_str());
                return std::wstring{};
            }
        };
        if (style.image)
        {
            const auto target = folder / (std::wstring(names[i]) + L".png");
            const auto size = skin.source == L"skn" ? writeDucklingPng(style, factory.Get(), target)
                                                    : writePng(*style.image, style.key, factory.Get(), target);
            if (skin.source == L"skn" && i == 2)
            {
                skin.statusSize = {static_cast<int>(size.cx), static_cast<int>(size.cy)};
            }
            if (skin.source == L"bps" || skin.source == L"ssf")
            {
                style.animation = saveAnimation(*style.image, size, L"animation");
            }
        }
        for (size_t index = 0; index < style.overlays.size(); ++index)
        {
            const auto target = folder / std::format(L"{}-overlay{}.png", names[i], index);
            auto& overlay = style.overlays[index];
            SIZE size{};
            try
            {
                size = writePng(*overlay.image, style.key, factory.Get(), target);
            }
            catch (const std::runtime_error&)
            {
                DeleteFileW(target.c_str());
                continue;
            }
            overlay.animation = saveAnimation(*overlay.image, size, std::format(L"animation{}", index));
        }
    }
    for (size_t i = 0; i < skin.icons.size(); ++i)
    {
        SIZE size{};
        for (size_t state = 0; state < skin.icons[i].size(); ++state)
        {
            const auto& icon = skin.icons[i][state];
            for (size_t frame = 0; frame < icon.frames.size(); ++frame)
            {
                const auto* bytes = icon.frames[frame] ? icon.frames[frame] : icon.strip;
                if (!bytes || (frame && bytes == icon.frames[0]))
                {
                    continue;
                }
                const auto target = folder / (std::wstring(statusFramePrefixes[frame]) + statusButtonImages[i][state]);
                try
                {
                    const auto dimensions = writePng(*bytes, skin.windows[2].key, factory.Get(), target,
                                                     icon.frames[frame] ? -1 : static_cast<int>(frame));
                    if (!frame)
                    {
                        size.cx = std::max(size.cx, dimensions.cx);
                        size.cy = std::max(size.cy, dimensions.cy);
                    }
                }
                catch (const std::runtime_error&)
                {
                    DeleteFileW(target.c_str());
                }
            }
        }
        auto& button = skin.buttons[i];
        if (extension == L".ssf" && button && size.cx && size.cy)
        {
            (*button)[2] = size.cx;
            (*button)[3] = size.cy;
        }
    }
    const auto text = manifest(skin, source.filename().native());
    outputFile(folder / L"skin.ini", reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
}

} // namespace

std::filesystem::path activeFolder(const std::filesystem::path& root)
{
    if (root.empty())
    {
        return {};
    }
    std::array<char, 33> raw{};
    std::ifstream active(root / L"active.txt", std::ios::binary);
    active.read(raw.data(), raw.size());
    const std::string_view id(raw.data(), static_cast<size_t>(active.gcount()));
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos)
    {
        return {};
    }
    const auto folder = root / id;
    wchar_t version[16]{};
    GetPrivateProfileStringW(L"skin", L"version", L"", version, ARRAYSIZE(version), (folder / L"skin.ini").c_str());
    return View(version) == skinCacheVersion ? folder : std::filesystem::path{};
}

bool importFile(const std::filesystem::path& source, const std::filesystem::path& root)
{
    try
    {
        const auto extension = lower(source.extension().native());
        require(!root.empty() &&
                (extension == L".ssf" || extension == L".qpys" || extension == L".bps" || extension == L".skn"));
        GUID guid{};
        wchar_t formatted[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, formatted, ARRAYSIZE(formatted)) == 39);
        std::wstring id = lower(std::wstring(formatted + 1, 36));
        std::erase(id, L'-');
        std::filesystem::create_directories(root);
        const auto folder = root / id;
        const auto pointer = root / (id + L".tmp");
        const auto active = root / L"active.txt";
        require(CreateDirectoryW(folder.c_str(), nullptr) != FALSE);
        struct PendingSkin
        {
            const std::filesystem::path& folder;
            const std::filesystem::path& pointer;
            bool active{};
            ~PendingSkin()
            {
                if (active)
                {
                    return;
                }
                DeleteFileW(pointer.c_str());
                try
                {
                    for (const auto& asset : std::filesystem::directory_iterator(folder))
                    {
                        DeleteFileW(asset.path().c_str());
                    }
                    RemoveDirectoryW(folder.c_str());
                }
                catch (...)
                {
                }
            }
        } pending{folder, pointer};
        convert(source, folder);
        std::string bytes(id.size(), '\0');
        std::ranges::transform(id, bytes.begin(),
                               [](wchar_t digit)
                               {
                                   return static_cast<char>(digit);
                               });
        outputFile(pointer, bytes.data(), bytes.size());
        require(MoveFileExW(pointer.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
                FALSE);
        pending.active = true;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

} // namespace ime::skin
