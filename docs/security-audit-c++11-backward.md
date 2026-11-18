# Security Audit Report: Valijson (full repository)

| Field | Value |
|-------|-------|
| Date | 2026-11-18 |
| Scope | Entire repository on disk (`include/valijson`, `inspector/`, `examples/`, CMake/CI, fuzzing, thirdparty integration as consumed by Valijson) |
| Branch (report committed on) | `security-audit/c++11-backward` |
| Reviewer | Security Review subagent |

## Executive summary

Valijson — header-only валидатор JSON Schema Draft 7. Критичных уязвимостей (RCE, произвольное чтение/запись файлов через URI Valijson, обход авторизации) **не найдено**. Библиотека сама не ходит в сеть и не открывает файлы — только через колбэки приложения (`fetchDoc`).

Для **недоверенных** схем и документов основной класс рисков — **DoS**: ReDoS на `pattern`/`patternProperties`, неограниченная рекурсия parse/validate, квадратичный `uniqueItems`, полный перебор веток `oneOf`, рост `regexesCache`. Второй блок — **exception safety**: при `VALIJSON_USE_EXCEPTIONS=0` остаются пути с исключениями STL (`std::stoul`) и yaml-cpp (`Node::as<>()`), возможен `std::terminate`. Inspector/CLI — локальный DoS (re-parse на keystroke, `readAll()` без лимита, YAML с embedded `\0`).

**Статистика:** 0 Critical, 2 High, ~12 Medium, ~8 Low, ~6 Info.

## Что выглядит надёжно

| Область | Комментарий |
|--------|-------------|
| Циклы `$ref` | Явное обнаружение: `schema_parser.hpp:669-670` |
| URI `..` / пустой путь | Нормализация в `internal/uri.hpp` без OOB на пустой строке |
| `multipleOf` / cast в `int64_t` | Range-check до cast, non-finite quotient |
| Парсинг double | Locale-independent `parseDouble` |
| UTF-8 `minLength`/`maxLength` | `u8_strlen` с длиной буфера, embedded null |
| `file_utils::loadFile` | Верхняя граница ~4 GiB |
| nlohmann non-finite | NaN/Inf как null |
| hostname / IPv4/IPv6 | Линейные проверки без пользовательского regex |
| Property tree + no-exceptions | Shim `boost::throw_exception` → `throwRuntimeError` |
| yaml-cpp глубина parse | `DepthGuard<500>` в vendored парсере |
| Fuzzing | OSS-Fuzz + CIFuzz, RapidJSON `kParseIterativeFlag` |
| `$ref` doc cache | Кэш по URI снижает повторные fetch |

## Findings

### High

| Severity | Location | Finding |
|----------|----------|---------|
| High | `include/valijson/internal/json_pointer.hpp:195-234` | `std::stoul` вне контракта Valijson при `VALIJSON_USE_EXCEPTIONS=0` — catch обёрнут в `#if`; STL throw → `std::terminate`. Триггер: `$ref` / JSON Pointer с невалидным или переполненным индексом |
| High | `include/valijson/validation_visitor.hpp`, `schema_parser.hpp` | Stack overflow: нет лимита глубины parse/validate на глубоких `allOf`/`properties`/`items` |

### Medium

| Severity | Location | Finding |
|----------|----------|---------|
| Medium | `validation_visitor.hpp:1085-1095`, `1760-1761`; `validator.hpp:104-109` | ReDoS на `pattern` / `patternProperties` через `std::regex` без таймаута/лимита |
| Medium | `validation_visitor.hpp:1383-1417` | DoS `uniqueItems`: O(n²) + рекурсивный `equalTo` |
| Medium | `validation_visitor.hpp:1046-1056` | DoS `oneOf`: все ветки валидируются полностью |
| Medium | `adapters/yaml_cpp_adapter.hpp:311-337` | Исключения yaml-cpp (`as<>`) мимо `throwRuntimeError`; при exceptions=0 → terminate |
| Medium | `inspector/src/window.cpp:54-56`, `154-233` | Re-parse + validate на каждый keystroke без debounce |
| Medium | `inspector/src/window.cpp:251`, `265` | `QFile::readAll()` без лимита размера |
| Medium | `inspector/src/window.cpp:187`, `208` | `YAML::Load(constData())` обрезает на embedded `\0` |
| Medium | `validator.hpp:96` | Неограниченный `regexesCache` |
| Medium | `schema.hpp`, `schema_parser.hpp` | Неограниченное число subschemas / рост памяти от враждебной схемы |
| Medium | `examples/remote_resolution_url.cpp:32-40` | SSRF-шаблон: `$ref` URI уходит в cURL без whitelist (ответственность интегратора) |
| Medium | `adapters/rapidjson_adapter.hpp:48-63` | `RAPIDJSON_ASSERT` → `throw std::runtime_error` в обход `throwRuntimeError` |

### Low

| Severity | Location | Finding |
|----------|----------|---------|
| Low | `utils/yaml_cpp_utils.hpp:14-26` | Неполный catch в `loadDocument` (только `BadFile`/`ParserException`) |
| Low | `CMakeLists.txt:140-141`, `inspector/CMakeLists.txt` | `file(GLOB)` для yaml-cpp без whitelist исходников |
| Low | `.github/workflows/cmake.yml:82-83` | CI: GPG LLVM через `wget \| tee` без pin |
| Low | `.github/workflows/cifuzz.yml:17-26` | CIFuzz actions на `@master` (плавающая версия) |
| Low | `adapters/yaml_cpp_adapter.hpp:673-683` | O(n) `find()` по ключам YAML map |
| Low | `adapters/boost_json_adapter.hpp:78-79` | `as_array()` может бросать без shim при exceptions=0 |
| Low | `internal/json_pointer.hpp:59-65` | `%`-decode без проверки `value <= 255` |
| Low | `internal/uri.hpp:43-47` | Статический regex для URN на каждый `isUrn` |
| Low | `tests/fuzzing/oss-fuzz-build.sh:20` | Fuzz только с `VALIJSON_USE_EXCEPTIONS=1` |

### Info

| Severity | Location | Finding |
|----------|----------|---------|
| Info | `inspector/src/window.cpp:280-284` | `kWeakTypes` для YamlCpp — намеренно; ослабление типизации |
| Info | `schema_parser.hpp:628-636` | Remote `$ref` только через `fetchDoc` — политика колбэка |
| Info | `examples/valijson_nlohmann_bundled.hpp` | CI не проверяет sync с `bundle.sh` |
| Info | `thirdparty/*` | Vendored парсеры — отдельный CVE surface |
| Info | `exceptions.hpp:24-30` | При exceptions=0 — `abort()` (ожидаемо) |
| Info | `json_pointer` / `uri` / `multipleOf` | Известные регрессии из AGENTS.md закрыты тестами |

## Рекомендации

1. Публичные лимиты: `maxDepth`, `maxSchemaNodes`, `maxRegexCache`, размер документа / время validate.
2. Regex: не `std::regex` для untrusted; либо жёсткие лимиты + безопасный движок.
3. Exception contract: все адаптеры и `json_pointer` без необработанных STL/third-party throw при `VALIJSON_USE_EXCEPTIONS=0`.
4. Inspector: debounce, лимит размера, `YAML::Load(std::string(ptr, size))`, широкий catch.
5. CMake/CI: whitelist yaml-cpp sources; pin CI actions и LLVM key.
6. Документация: threat model для untrusted YAML, weak types, `fetchDoc`/SSRF.

## Out of scope / ограничения

- Статический анализатор (CodeQL/clang-tidy security) не запускался; findings — code review.
- Не аудировались все CVE в `thirdparty/*` — только точки потребления Valijson.
- Правки по findings в этом коммите не вносились.
