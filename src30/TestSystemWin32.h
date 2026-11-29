// ImageWalker by Zac Walker
// The self-tests' Windows side: fixtures written and read through WIC, Media Foundation set aside, the message loop,
// and the colours and file names Windows keeps.

#pragma once

#include "Win32.h"

#include "Files.h"
#include "MediaRuntime.h"
#include "PhotoFixtures.h"
#include "Theme.h"
#include "Tools.h"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace iw::tests
{
	namespace system_fixtures
	{
		// A path the tests write in Windows' spelling, as the system spells it: as written on Windows.
		inline std::filesystem::path fixture_path(const std::wstring_view windows)
		{
			return std::filesystem::path(windows);
		}

		// The name a file has on disk, as its folder spells it; empty when it is not there.
		inline std::wstring stored_name(const std::filesystem::path& path)
		{
			WIN32_FIND_DATAW found{};
			const HANDLE handle = FindFirstFileW(path.c_str(), &found);
			if (handle == INVALID_HANDLE_VALUE) return {};
			FindClose(handle);
			return found.cFileName;
		}

		// Whether two spellings that differ only in case name one file, as NTFS's do.
		inline bool names_ignore_case()
		{
			return true;
		}

		// Windows lets no one else rename or write a file a handle holds open without sharing it.
		inline bool held_files_are_exclusive()
		{
			return true;
		}

		// A program file the tool tests discover, spelled as written: Windows finds .exe images in any case.
		inline std::wstring program_fixture(const std::wstring_view windows)
		{
			return std::wstring(windows);
		}

		template <class Reporter> void check_program_names(Reporter& reporter)
		{
			reporter.check(!tools::declaration_is_usable({L"run.cmd", L"{exe-path} {item-path}"}),
			               L"a Windows tool is an .exe image, never a script");
		}

		// Writes an 8 x 8 JPEG whose camera and capture fields are EXIF ASCII, the type cameras use.
		inline bool write_exif_jpeg(const std::filesystem::path& path)
		{
			IWICImagingFactory* factory = nullptr;
			IWICStream* stream = nullptr;
			IWICBitmapEncoder* encoder = nullptr;
			IWICBitmapFrameEncode* frame = nullptr;
			IPropertyBag2* properties = nullptr;
			IWICMetadataQueryWriter* writer = nullptr;
			const auto set_text = [&writer](const wchar_t* query, const char* text)
			{
				PROPVARIANT value{};
				value.vt = VT_LPSTR;
				value.pszVal = const_cast<char*>(text);
				return SUCCEEDED(writer->SetMetadataByName(query, &value));
			};
			bool written = false;
			WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
			std::vector<BYTE> pixels(8 * 8 * 3, 0x80);
			if (SUCCEEDED(
					CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
			    SUCCEEDED(factory->CreateStream(&stream)) &&
			    SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
			    SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
			    SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
			    SUCCEEDED(encoder->CreateNewFrame(&frame, &properties)) && SUCCEEDED(frame->Initialize(properties)) &&
			    SUCCEEDED(frame->SetSize(8, 8)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
			    format == GUID_WICPixelFormat24bppBGR && SUCCEEDED(frame->GetMetadataQueryWriter(&writer)) &&
			    set_text(L"/app1/ifd/{ushort=271}", "TestCam") && set_text(L"/app1/ifd/{ushort=272}", "QA-9000  ") &&
			    set_text(L"/app1/ifd/exif/{ushort=36867}", "2025:07:14 10:20:30") &&
			    SUCCEEDED(frame->WritePixels(8, 8 * 3, static_cast<UINT>(pixels.size()), pixels.data())) &&
			    SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()))
				written = true;
			for (IUnknown* value :
			     std::initializer_list<IUnknown*>{writer, properties, frame, encoder, stream, factory})
				if (value) value->Release();
			return written;
		}

		template <class Reporter> void check_contrast_colours(Reporter& reporter)
		{
			using theme::Look;
			using theme::Role;
			reporter.check(theme::color_of(Look::contrast, Role::highlight).pack() == GetSysColor(COLOR_HIGHLIGHT) &&
			                   theme::color_of(Look::contrast, Role::highlightText).pack() ==
			                       GetSysColor(COLOR_HIGHLIGHTTEXT),
			               L"contrast themes retain the Windows selection colours instead of application colours");
		}
	}

	namespace orientation_fixtures
	{
		inline bool photo_writer_available()
		{
			return true;
		}

		inline void release_all(const std::initializer_list<IUnknown*> values)
		{
			for (auto* value : values)
				if (value) value->Release();
		}

		inline std::filesystem::path system_profile(const wchar_t* name)
		{
			wchar_t folder[MAX_PATH]{};
			const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
			if (!length || length >= MAX_PATH) return {};
			auto path = std::filesystem::path(folder) / L"spool" / L"drivers" / L"color" / name;
			std::error_code error;
			return std::filesystem::is_regular_file(path, error) ? path : std::filesystem::path{};
		}

		inline GUID container_format(const Container container)
		{
			switch (container)
			{
			case Container::png: return GUID_ContainerFormatPng;
			case Container::tiff: return GUID_ContainerFormatTiff;
			case Container::jpeg: break;
			}
			return GUID_ContainerFormatJpeg;
		}

		inline bool write_photo(const std::filesystem::path& path, const files::DecodedImage& stored,
		                        const Photo& photo)
		{
			IWICImagingFactory* factory = nullptr;
			IWICBitmap* bitmap = nullptr;
			IWICStream* stream = nullptr;
			IWICBitmapEncoder* encoder = nullptr;
			IWICBitmapFrameEncode* frame = nullptr;
			IPropertyBag2* properties = nullptr;
			IWICMetadataQueryWriter* writer = nullptr;
			IWICColorContext* profile = nullptr;
			const UINT stride = static_cast<UINT>(stored.width) * 4;
			bool written = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
			                                          IID_PPV_ARGS(&factory))) &&
			               SUCCEEDED(factory->CreateBitmapFromMemory(stored.width, stored.height,
			                                                         GUID_WICPixelFormat32bppBGRA, stride,
			                                                         stride * static_cast<UINT>(stored.height),
			                                                         reinterpret_cast<BYTE*>(const_cast<std::uint32_t*>(
																		 stored.pixels.data())),
			                                                         &bitmap)) &&
			               SUCCEEDED(factory->CreateStream(&stream)) &&
			               SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
			               SUCCEEDED(factory->CreateEncoder(container_format(photo.container), nullptr, &encoder)) &&
			               SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
			               SUCCEEDED(encoder->CreateNewFrame(&frame, &properties)) &&
			               SUCCEEDED(frame->Initialize(properties)) &&
			               SUCCEEDED(frame->SetSize(stored.width, stored.height));
			const bool jpeg = photo.container == Container::jpeg;
			WICPixelFormatGUID format = photo.cmyk ? GUID_WICPixelFormat32bppCMYK
			                            : jpeg     ? GUID_WICPixelFormat24bppBGR
			                                       : GUID_WICPixelFormat32bppBGRA;
			written = written && SUCCEEDED(frame->SetPixelFormat(&format));
			if (written && !photo.profile.empty())
				written = SUCCEEDED(factory->CreateColorContext(&profile)) &&
				          SUCCEEDED(profile->InitializeFromFilename(photo.profile.c_str())) &&
				          SUCCEEDED(frame->SetColorContexts(1, &profile));
			if (written && (photo.orientation || photo.camera || photo.pngText))
				written = SUCCEEDED(frame->GetMetadataQueryWriter(&writer));
			const auto set = [&writer](const std::wstring& query, PROPVARIANT value)
			{
				return SUCCEEDED(writer->SetMetadataByName(query.c_str(), &value));
			};
			const auto text = [&set](const std::wstring& query, const char* value)
			{
				PROPVARIANT property{};
				property.vt = VT_LPSTR;
				property.pszVal = const_cast<char*>(value);
				return set(query, property);
			};
			const auto number = [&set](const std::wstring& query, const int value)
			{
				PROPVARIANT property{};
				property.vt = VT_UI2;
				property.uiVal = static_cast<USHORT>(value);
				return set(query, property);
			};
			const std::wstring ifd = jpeg ? L"/app1/ifd" : L"/ifd";
			if (written && photo.orientation) written = number(ifd + L"/{ushort=274}", photo.orientation);
			if (written && photo.camera)
			{
				PROPVARIANT note{};
				note.vt = VT_BLOB;
				note.blob.cbSize = static_cast<ULONG>(maker_note().size());
				note.blob.pBlobData = const_cast<BYTE*>(maker_note().data());
				written = text(ifd + L"/{ushort=271}", "TestCam") && text(ifd + L"/{ushort=272}", "QA-9000") &&
				          text(ifd + L"/exif/{ushort=36867}", "2025:07:14 10:20:30") &&
				          text(ifd + L"/gps/{ushort=1}", "N") && set(ifd + L"/exif/{ushort=37500}", note) &&
				          number(ifd + L"/exif/{ushort=40962}", stored.width) &&
				          number(ifd + L"/exif/{ushort=40963}", stored.height);
				if (written && photo.orientation)
				{
					const auto orientation = std::to_wstring(photo.orientation);
					PROPVARIANT xmp{};
					xmp.vt = VT_LPWSTR;
					xmp.pwszVal = const_cast<wchar_t*>(orientation.c_str());
					written = set(jpeg ? L"/xmp/tiff:Orientation" : L"/ifd/xmp/tiff:Orientation", xmp);
				}
			}
			if (written && photo.pngText) written = text(L"/tEXt/{str=Author}", photo.pngText);
			written = written && SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) &&
			          SUCCEEDED(encoder->Commit());
			release_all({profile, writer, properties, frame, encoder, stream, bitmap, factory});
			return written;
		}

		// Reads a value from a photo's first frame as text; numbers are decimal, absent is empty.
		inline std::wstring property_text(const std::filesystem::path& path, const wchar_t* query)
		{
			IWICImagingFactory* factory = nullptr;
			IWICBitmapDecoder* decoder = nullptr;
			IWICBitmapFrameDecode* frame = nullptr;
			IWICMetadataQueryReader* reader = nullptr;
			std::wstring result;
			PROPVARIANT value;
			PropVariantInit(&value);
			if (SUCCEEDED(
					CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
			    SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
			                                                 WICDecodeMetadataCacheOnDemand, &decoder)) &&
			    SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetMetadataQueryReader(&reader)) &&
			    SUCCEEDED(reader->GetMetadataByName(query, &value)))
			{
				if (value.vt == VT_UI2) result = std::to_wstring(value.uiVal);
				else if (value.vt == VT_UI4) result = std::to_wstring(value.ulVal);
				else if (value.vt == VT_LPWSTR && value.pwszVal) result = value.pwszVal;
				else if (value.vt == VT_LPSTR && value.pszVal)
					for (const char* character = value.pszVal; *character; ++character)
						result.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*character)));
				else if (value.vt == VT_BLOB)
					for (ULONG index = 0; index < value.blob.cbSize; ++index)
						result += std::format(L"{:02x}", value.blob.pBlobData[index]);
				else result = L"(present)";
			}
			PropVariantClear(&value);
			release_all({reader, frame, decoder, factory});
			return result;
		}

		// The colour space of each ICC profile a photo carries, such as "RGB " or "CMYK".
		inline std::vector<std::string> profile_spaces(const std::filesystem::path& path)
		{
			IWICImagingFactory* factory = nullptr;
			IWICBitmapDecoder* decoder = nullptr;
			IWICBitmapFrameDecode* frame = nullptr;
			std::vector<std::string> result;
			UINT count = 0;
			if (SUCCEEDED(
					CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
			    SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
			                                                 WICDecodeMetadataCacheOnDemand, &decoder)) &&
			    SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetColorContexts(0, nullptr, &count)) &&
			    count && count < 16)
			{
				std::vector<IWICColorContext*> contexts(count, nullptr);
				bool created = true;
				for (auto*& context : contexts) created = created && SUCCEEDED(factory->CreateColorContext(&context));
				if (created && SUCCEEDED(frame->GetColorContexts(count, contexts.data(), &count)))
					for (auto* context : contexts)
					{
						WICColorContextType type{};
						UINT size = 0;
						if (FAILED(context->GetType(&type)) || type != WICColorContextProfile ||
						    FAILED(context->GetProfileBytes(0, nullptr, &size)) || size < 20)
							continue;
						std::vector<BYTE> bytes(size);
						if (SUCCEEDED(context->GetProfileBytes(size, bytes.data(), &size)))
							result.emplace_back(reinterpret_cast<const char*>(bytes.data()) + 16, 4);
					}
				for (auto* context : contexts)
					if (context) context->Release();
			}
			release_all({frame, decoder, factory});
			return result;
		}
	}

	namespace media_fixtures
	{
		inline bool has_no_normal_media_imports()
		{
			const auto* image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
			if (!image) return false;
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
			if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return false;
			const auto* header = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos->e_lfanew);
			if (header->Signature != IMAGE_NT_SIGNATURE || header->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC)
				return false;
			const auto size = header->OptionalHeader.SizeOfImage;
			const auto directory = header->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
			if (!directory.VirtualAddress) return true;
			if (directory.VirtualAddress >= size || directory.Size > size - directory.VirtualAddress) return false;
			const auto* imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(image + directory.VirtualAddress);
			for (size_t index = 0; index < directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR); ++index)
			{
				const auto nameRva = imports[index].Name;
				if (!nameRva) return true;
				if (nameRva >= size) return false;
				const auto* name = reinterpret_cast<const char*>(image + nameRva);
				if (!std::memchr(name, '\0', size - nameRva)) return false;
				for (const auto* optional : {"mfplat.dll", "mfreadwrite.dll", "mfplay.dll", "mf.dll"})
					if (_stricmp(name, optional) == 0) return false;
			}
			return false;
		}

		template <class Reporter> void check_media_imports(Reporter& reporter)
		{
			reporter.check(has_no_normal_media_imports(),
			               L"the executable has no normal imports from optional Windows Media Foundation DLLs");
		}

		// Waits on the test thread, which stands in for the UI thread: posted UI work runs here.
		inline bool wait_until(const std::function<bool()>& ready, const std::chrono::milliseconds timeout)
		{
			const auto end = std::chrono::steady_clock::now() + timeout;
			do
			{
				MSG message{};
				while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
				{
					if (message.message == WM_QUIT)
					{
						PostQuitMessage(static_cast<int>(message.wParam));
						return false;
					}
					TranslateMessage(&message);
					DispatchMessageW(&message);
				}
				::platform::pump_ui_tasks();
				if (ready()) return true;
				Sleep(10);
			} while (std::chrono::steady_clock::now() < end);
			return ready();
		}

		// Media Foundation set aside, as on a Windows edition without it.
		using WithoutSystemMedia = media::native::testing::ScopedUnavailableBackend;

		template <class Reporter> void check_unavailable_injection(Reporter& reporter)
		{
			reporter.check(!media::native::acquire(), L"unavailable-backend injection blocks native API acquisition");
			{
				media::native::testing::ScopedUnavailableBackend nested;
				reporter.check(!media::native::acquire(), L"nested availability overrides remain unavailable");
			}
			reporter.check(!media::native::acquire(), L"nested availability override restores its prior state");
		}
	}
}
