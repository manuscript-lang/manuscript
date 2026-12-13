import (
	Bytes from "@std/bytes.ms",

	NS_HTML, NS_MATH, bytes_equal_fold from "@std/internal/html/text.ms",
	ascii_lower from "@std/internal/text/ascii.ms",
)

// Open-addressing slots (key modulo 521, linear probing, 0 for empty) of the packed
// short names (length, then up to six lower-case bytes).
export SHORT_SLOT_KEYS := [
	0, 1803651725419886, 5963048445292, 0, 0, 0, 0, 0, 6010427438184, 0, 0, 0, 0, 0,
	5997543582821, 0, 0, 1815793833175909, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	1811378640351086, 0, 0, 0, 56911470, 18998719348, 0, 0, 57044850, 0, 0, 0, 0,
	5916139481455, 0, 0, 0, 0, 0, 0, 58155634, 5924629278578, 0, 1808032642461284, 0, 0,
	0, 0, 0, 0, 0, 0, 19116355444, 5993147625573, 5993249006963, 0, 0, 19116161637, 0,
	0, 0, 0, 0, 0, 0, 1812473840952690, 0, 0, 5920283782763, 5950466253168, 0, 0, 0, 0,
	0, 0, 18897527653, 0, 0, 0, 5928756077938, 19014972520, 5997693330283, 0, 0,
	5916107304547, 0, 0, 0, 0, 0, 0, 5993433492581, 19014972011, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 5971874046821, 5997408185445, 18830422885, 0, 0, 0, 0, 18931343716,
	5967411701106, 5993431921268, 1815793833569895, 0, 57898338, 0, 0, 0, 0, 0, 0,
	1803634495219058, 0, 0, 0, 0, 0, 0, 161132, 57898352, 18998193767, 18864239459, 0,
	0, 0, 58223984, 1795929642987374, 0, 0, 0, 0, 0, 1815784992236916, 0, 0, 0, 0, 0, 0,
	0, 0, 19015234657, 1811369983500665, 0, 0, 159596, 1815776367699314, 0, 0, 0, 0,
	159081, 0, 0, 0, 19032662642, 159086, 159087, 18931607400, 1815784991256419, 0,
	159091, 0, 0, 158052, 0, 0, 0, 0, 0, 1811318342771572, 0, 0, 0, 0, 0, 19116613998,
	19065826919, 0, 158067, 0, 0, 1803643371091312, 0, 0, 0, 1799253629103975, 0,
	19015233141, 0, 57700965, 157037, 5967680136548, 0, 0, 0, 0, 0, 0, 0, 0,
	6006132467055, 0, 57240935, 0, 0, 0, 0, 0, 0, 1801478657566066, 19115634032, 0, 0,
	0, 156019, 18932196710, 0, 19099776883, 0, 0, 0, 0, 0, 0, 0, 0, 1795929357512820, 0,
	0, 0, 0, 5915988813678, 0, 56779881, 1797106464747374, 0, 1798119976493427, 0, 0,
	56779887, 18947993454, 19116877168, 57565558, 1811369782570864, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 5924578227059, 5997425812601, 0, 0, 0, 0, 56912242, 19049506158,
	5967410653537, 0, 56912246, 0, 5980229362029, 1809140829220968, 0, 0, 0, 0,
	56911212, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 18998718059, 18898449005, 0, 0,
	5950382568820, 57369188, 0, 0, 0, 18863977569, 0, 57828716, 1811369782567271, 0, 0,
	0, 0, 5993314479212, 0, 18981940836, 0, 0, 1815772359058788, 0, 57502062, 0,
	18898447988, 0, 0, 0, 5916106253413, 1801452753613413, 0, 0, 56716404, 0,
	1811400115647860, 1804738586832229, 0, 0, 0, 0, 0, 353, 354, 19031747941, 0, 0,
	1815729124041576, 0, 0, 361, 19132935525, 56848236, 5976151520628, 1815720818733172,
	1817988343619952, 1811369765597305, 368, 369, 1803634629634164, 371, 57500016, 373,
	0, 0, 0, 0, 0, 0, 57500024, 0, 0, 5997492924276, 0, 18813706866, 0, 0, 0, 0,
	57898599, 0, 0, 0, 0, 1816811740292468, 0, 0, 0, 0, 160868, 19183853936, 0, 157745,
	157746, 157747, 157748, 157749, 157750, 160354, 160872, 57897571, 19014969710,
	19133984869, 160882, 1798137156232562, 160884, 0, 18814756193, 1809132372389732, 0,
	160368, 18848115827, 0, 0, 160372, 57438071, 58089842, 5933185000804, 0, 0, 0,
	18999111536, 5993230594149, 1811369748624754, 0, 5997525819748, 0, 0, 0,
	1811369916588388, 158825, 0, 1815815325508973, 18848113765, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 1795985410647412, 0, 0, 0, 1811370034033268, 0, 0, 0, 0, 1811370033573751,
	1806933432952174, 19100164729, 0, 0, 157810, 0, 0, 0, 156772, 1812486658289780,
	1815729307738996, 5950364804965, 0, 1798180122551411, 0, 0, 156780, 0, 0, 0,
	1815772409258853, 0, 0, 0, 156788, 5937563790693, 18831336569, 1815720768857444, 0,
	0, 0, 156274, 56781159, 57241203, 0, 1804798499055972, 0, 0, 0, 0, 1812499325020515,
	57832547, 0, 0, 0, 0, 0, 18847724645, 18932329836, 0, 6005998777701, 0, 0, 0, 0, 0,
	5967662381172
]
// The atom stored at each slot of SHORT_SLOT_KEYS.
export SHORT_SLOT_IDS := [
	0, 110, 139, 0, 0, 0, 0, 0, 366, 0, 0, 0, 0, 0, 351, 0, 0, 332, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 274, 0, 0, 0, 68, 144, 0, 0, 88, 0, 0, 0, 0, 22, 0, 0, 0, 0, 0, 0,
	365, 49, 0, 141, 0, 0, 0, 0, 0, 0, 0, 0, 318, 307, 317, 0, 0, 316, 0, 0, 0, 0, 0, 0,
	0, 284, 0, 0, 33, 129, 0, 0, 0, 0, 0, 0, 82, 0, 0, 0, 64, 154, 353, 0, 0, 21, 0, 0,
	0, 0, 0, 0, 334, 152, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 180, 341, 27, 0, 0, 0, 0,
	105, 162, 330, 333, 0, 335, 0, 0, 0, 0, 0, 0, 106, 0, 0, 0, 0, 0, 0, 359, 337, 140,
	66, 0, 0, 0, 369, 7, 0, 0, 0, 0, 0, 329, 0, 0, 0, 0, 0, 0, 0, 0, 161, 245, 0, 0,
	184, 323, 0, 0, 0, 0, 165, 0, 0, 0, 176, 168, 169, 111, 327, 0, 170, 0, 0, 119, 0,
	0, 0, 0, 0, 183, 0, 0, 0, 0, 0, 324, 280, 0, 127, 0, 0, 109, 0, 0, 0, 69, 0, 159, 0,
	285, 79, 173, 0, 0, 0, 0, 0, 0, 0, 0, 364, 0, 122, 0, 0, 0, 0, 0, 0, 87, 305, 0, 0,
	0, 19, 113, 0, 298, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 9, 0, 29, 37, 0, 38, 0,
	0, 30, 118, 331, 175, 211, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 45, 343, 0, 0, 0, 0, 70,
	271, 157, 0, 73, 0, 277, 164, 0, 0, 0, 0, 65, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 143,
	91, 0, 0, 123, 135, 0, 0, 0, 59, 0, 295, 204, 0, 0, 0, 0, 319, 0, 138, 0, 0, 321, 0,
	166, 0, 86, 0, 0, 0, 20, 85, 0, 0, 13, 0, 275, 120, 0, 0, 0, 0, 0, 1, 26, 174, 0, 0,
	311, 0, 0, 117, 350, 47, 202, 309, 361, 200, 276, 290, 108, 304, 151, 358, 0, 0, 0,
	0, 0, 0, 155, 0, 0, 347, 0, 2, 0, 0, 0, 0, 338, 0, 0, 0, 0, 342, 0, 0, 0, 0, 344,
	368, 0, 99, 100, 101, 102, 103, 104, 292, 348, 326, 148, 356, 352, 40, 355, 0, 17,
	163, 0, 300, 50, 0, 0, 301, 147, 363, 80, 0, 0, 0, 146, 315, 192, 0, 349, 0, 0, 0,
	224, 142, 0, 339, 46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 259, 0, 0, 0, 0, 258,
	136, 303, 0, 0, 112, 0, 0, 0, 62, 288, 313, 121, 0, 57, 0, 0, 74, 0, 0, 0, 322, 0,
	0, 0, 78, 97, 35, 308, 0, 0, 0, 36, 32, 125, 0, 130, 0, 0, 0, 0, 289, 302, 0, 0, 0,
	0, 0, 44, 115, 0, 362, 0, 0, 0, 0, 0, 171
]
// Open-addressing slots (key modulo 521, linear probing, 0 for empty) of the hashes of
// long names.
export LONG_SLOT_KEYS := [
	0, 0, 0, 122400320694196, 0, 0, 229460576966743, 0, 0, 39185283551852,
	117420063389388, 40682423108254, 229478716994177, 254412674388852, 0,
	254371384141143, 0, 0, 229477620909176, 2319281517582, 0, 0, 0, 83444749516922,
	254412802222469, 232845205141928, 0, 0, 83934448408985, 0, 254143013095176, 0, 0, 0,
	0, 0, 0, 229476370969759, 232840079627301, 0, 0, 0, 0, 253927160738802, 0,
	81086033540641, 253902312071024, 0, 0, 57035255204631, 83727239903704,
	229461886328879, 0, 0, 0, 77570281223870, 254412713022611, 0, 229463082301579, 0,
	224408047524068, 0, 0, 0, 232836551220473, 0, 254614395355427, 0, 0, 0, 0,
	8561555269772, 0, 0, 0, 0, 254412711122545, 254164213167701, 229477644472503,
	49155062290748, 106729841165280, 254415337937861, 75709808377100, 254529063021893,
	0, 0, 229477630155952, 257538629732977, 0, 0, 271938799828931, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 194029230122231, 226079766973516, 0, 0, 0, 0, 0, 246929790499816, 0, 0, 0, 0,
	259427457105554, 204384815827201, 229459150394347, 254460343628858, 0, 0, 0, 0, 0,
	0, 229482943307215, 232850219539349, 0, 0, 0, 0, 254022150074709, 254613960499713,
	212666035018592, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 220401943314750, 232958064169859,
	254119003325036, 254584456762593, 0, 254033617966716, 0, 0, 0, 253825146487604, 0,
	0, 0, 0, 229477638450341, 253948933284630, 0, 0, 0, 254412713267586, 0, 0, 0, 0,
	229463236929797, 229479071289964, 232837866946160, 0, 0, 0, 0, 229478424054275, 0,
	0, 0, 67517188597312, 0, 0, 0, 0, 0, 0, 0, 0, 86634213961918, 0, 232841600445206, 0,
	0, 254315676376265, 0, 0, 0, 0, 232827451041770, 83444749873980, 0, 0, 0,
	236419199961877, 229481558418959, 0, 0, 0, 0, 232837473215559, 197894262714719, 0,
	0, 0, 0, 0, 247885514752077, 0, 224403523061754, 231525256323824, 278531945027264,
	229473570083839, 229477623499788, 0, 0, 0, 0, 175255844693089, 229462174308676,
	229485079540173, 0, 0, 0, 83934448803584, 0, 217522017965310, 218260403063581, 0, 0,
	0, 0, 229459716938729, 0, 254412764084964, 0, 0, 0, 0, 0, 0, 0, 253902405758489,
	229472129207312, 83825238029315, 232824395968682, 254412731891862, 40508520717637,
	0, 0, 229477620902120, 0, 220401951272621, 0, 0, 230687948579959, 0,
	154451805055096, 201092964985602, 224644712943918, 0, 0, 229470074953305,
	162143571221432, 232958064572199, 0, 232845787468043, 254528885995142,
	254371163069640, 0, 0, 0, 0, 0, 254571289572974, 87791747564169, 153391350516134, 0,
	0, 18623698026676, 204547524255019, 0, 213455497732670, 83952898205042,
	254412082427368, 0, 0, 0, 243421917184946, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	221767794735049, 0, 12883508557841, 229477623340450, 0, 253937447959613,
	232826336990711, 0, 0, 229462173354293, 0, 220401960113006, 232845848086436,
	229468225744609, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 87791768678784, 273661053224476,
	229813112404299, 254412090273672, 0, 0, 0, 0, 229482290764308, 0, 229461890524780,
	229483072608691, 84301604030783, 0, 219128402439845, 0, 0, 0, 0, 0, 0, 0,
	229477628097746, 0, 0, 254608355911732, 0, 0, 0, 0, 0, 0, 229474547187701, 0,
	230688689706208, 0, 0, 0, 0, 215689626680520, 0, 0, 0, 0, 253927155707835, 0,
	254570868878594, 0, 229470109324305, 0, 0, 254164213319094, 0, 0, 0, 0, 0,
	83321664197270, 234143297985054, 0, 0, 0, 229477618177946, 254528239879715,
	254370892562912, 229477624561762, 240024844430451, 0, 0, 87791755522040, 0, 0, 0, 0,
	0, 0, 0, 254336260402929, 0, 0, 0, 0, 0, 0, 0, 0, 0, 229464706527773,
	232832662485161, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 143892782447883, 0, 254412567404007,
	253945369088477, 0, 229477635935231, 200171877114755, 0, 229463065711754, 0, 0,
	83424512010074, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	232845804274647, 230688420575418, 253841884220919, 0, 0, 237910277504316, 0, 0, 0,
	0, 0, 229462175750528, 0, 0, 0, 229459127764030, 0, 0, 0, 0, 0, 107182834625652,
	229482434843354, 232834896871875, 0, 0, 0, 0, 261718652188186, 0, 0, 0, 0, 0, 0, 0,
	229461630231251, 229477635937376, 0, 0, 0, 83956719174967, 0, 0, 0, 0,
	1628798302871, 0, 0, 0, 0, 0, 229477719230704, 0, 232958064493250, 0, 0, 0, 0, 0, 0,
	254310496149660, 0
]
// The atom stored at each slot of LONG_SLOT_KEYS.
export LONG_SLOT_IDS := [
	0, 0, 0, 264, 0, 0, 31, 0, 0, 182, 217, 34, 279, 252, 0, 181, 0, 0, 198, 212, 0, 0,
	0, 207, 267, 256, 0, 0, 241, 0, 149, 0, 0, 0, 0, 0, 0, 177, 239, 0, 0, 0, 0, 61, 0,
	186, 48, 0, 0, 58, 221, 42, 0, 0, 0, 188, 255, 0, 67, 0, 126, 0, 0, 0, 227, 0, 346,
	0, 0, 0, 0, 226, 0, 0, 0, 0, 253, 131, 270, 116, 95, 272, 4, 297, 0, 0, 222, 230, 0,
	0, 325, 0, 0, 0, 0, 0, 0, 0, 0, 0, 23, 223, 0, 0, 0, 0, 0, 281, 0, 0, 0, 0, 158,
	291, 8, 287, 0, 0, 0, 0, 0, 0, 328, 269, 0, 0, 0, 0, 83, 345, 5, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 206, 231, 114, 320, 0, 98, 0, 0, 0, 25, 0, 0, 0, 0, 251, 77, 0, 0, 0,
	257, 0, 0, 0, 0, 71, 286, 237, 0, 0, 0, 0, 278, 0, 0, 0, 268, 0, 0, 0, 0, 0, 0, 0,
	0, 15, 0, 246, 0, 0, 160, 0, 0, 0, 0, 213, 209, 0, 0, 0, 250, 299, 0, 0, 0, 0, 229,
	55, 0, 0, 0, 0, 0, 283, 0, 124, 228, 14, 145, 215, 0, 0, 0, 0, 367, 52, 156, 0, 0,
	0, 242, 0, 76, 357, 0, 0, 0, 0, 18, 0, 265, 0, 0, 0, 0, 0, 0, 0, 56, 137, 235, 194,
	262, 225, 0, 0, 197, 0, 208, 0, 0, 92, 0, 266, 190, 133, 0, 0, 128, 191, 236, 0,
	260, 296, 179, 0, 0, 0, 0, 0, 314, 232, 90, 0, 0, 249, 195, 0, 24, 247, 193, 0, 0,
	0, 294, 0, 0, 0, 0, 0, 0, 0, 0, 0, 84, 0, 93, 214, 0, 72, 205, 0, 0, 51, 0, 210,
	263, 107, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 238, 360, 167, 196, 0, 0, 0, 0, 306, 0,
	43, 336, 254, 0, 201, 0, 0, 0, 0, 0, 0, 0, 218, 0, 0, 340, 0, 0, 0, 0, 0, 0, 153, 0,
	96, 0, 0, 0, 0, 41, 0, 0, 0, 0, 60, 0, 310, 0, 132, 0, 0, 134, 0, 0, 0, 0, 0, 189,
	282, 0, 0, 0, 185, 293, 178, 216, 354, 0, 0, 233, 0, 0, 0, 0, 0, 0, 0, 172, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 81, 219, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 11, 0, 240, 75, 0, 243, 12,
	0, 63, 0, 0, 203, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 261, 94, 28,
	0, 0, 199, 0, 0, 0, 0, 0, 53, 0, 0, 0, 6, 0, 0, 0, 0, 0, 187, 312, 220, 0, 0, 0, 0,
	54, 0, 0, 0, 0, 0, 0, 0, 39, 244, 0, 0, 0, 248, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0, 273,
	0, 234, 0, 0, 0, 0, 0, 0, 150, 0
]

// The atom of the lower-cased name `src[start, end)`, or 0 when it is not a known tag
// name.
export fn atom_of_range(src &Bytes, start, end UInt) Int {
	length := end - start
	if length == 0 { return 0 }

	if length <= 6 {
		var key = length.to_int() or 0
		for i in start..end {
			key = key * 256 + ascii_lower(src.get(i).to_int())
		}
		return atom_short(key)
	}

	var hash = 5381
	for i in start..end {
		hash = (hash * 33 + ascii_lower(src.get(i).to_int())) % 281474976710656
	}

	candidate := atom_long(hash)
	if candidate == 0 { return 0 }
	if (
		bytes_equal_fold(src, start, atom_name(candidate).view_bytes())
		and length == atom_name(candidate).length()
	) {
		return candidate
	}

	return 0
}

// The atom of a name that is already a string; only a few mixed-case names matter.
export fn atom_of_text(name &String) Int {
	if name == "foreignObject" { return A_FOREIGNOBJECT }
	return 0
}

export A_A := 1
export A_ADDRESS := 8
export A_ANNOTATION_XML := 15
export A_BASE := 27
export A_BASEFONT := 28
export A_BGSOUND := 31
export A_BODY := 35
export A_BR := 36
export A_BUTTON := 37
export A_CAPTION := 39
export A_COL := 47
export A_COLGROUP := 48
export A_DD := 62
export A_DIV := 73
export A_DT := 78
export A_FONT := 86
export A_FOREIGNOBJECT := 89
export A_FORM := 91
export A_FRAME := 97
export A_FRAMESET := 98
export A_H1 := 99
export A_H6 := 104
export A_HEAD := 105
export A_HTML := 115
export A_IFRAME := 120
export A_IMG := 122
export A_INPUT := 123
export A_KEYGEN := 136
export A_LI := 142
export A_LINK := 143
export A_LISTING := 145
export A_MALIGNMARK := 149
export A_MATH := 154
export A_META := 161
export A_MGLYPH := 164
export A_NOBR := 176
export A_NOEMBED := 177
export A_NOFRAMES := 178
export A_NOSCRIPT := 181
export A_OL := 184
export A_OPTGROUP := 272
export A_OPTION := 274
export A_P := 276
export A_PLAINTEXT := 282
export A_PRE := 285
export A_RTC := 302
export A_RUBY := 303
export A_SCRIPT := 309
export A_SELECT := 313
export A_STYLE := 334
export A_SVG := 338
export A_TABLE := 341
export A_TBODY := 343
export A_TD := 344
export A_TEMPLATE := 345
export A_TEXTAREA := 346
export A_TFOOT := 347
export A_TH := 348
export A_THEAD := 349
export A_TITLE := 351
export A_TR := 352
export A_UL := 359
export A_XMP := 369
// Atom names, indexed by atom; 0 is no atom.
export ATOM_NAMES := [
	"", "a", "abbr", "accept", "accept-charset", "accesskey", "acronym", "action",
	"address", "align", "allowfullscreen", "allowpaymentrequest", "allowusermedia",
	"alt", "annotation", "annotation-xml", "applet", "area", "article", "as", "aside",
	"async", "audio", "autocomplete", "autofocus", "autoplay", "b", "base", "basefont",
	"bdi", "bdo", "bgsound", "big", "blink", "blockquote", "body", "br", "button",
	"canvas", "caption", "center", "challenge", "charset", "checked", "cite", "class",
	"code", "col", "colgroup", "color", "cols", "colspan", "command", "content",
	"contenteditable", "contextmenu", "controls", "coords", "crossorigin", "data",
	"datalist", "datetime", "dd", "default", "defer", "del", "desc", "details", "dfn",
	"dialog", "dir", "dirname", "disabled", "div", "dl", "download", "draggable",
	"dropzone", "dt", "em", "embed", "enctype", "face", "fieldset", "figcaption",
	"figure", "font", "footer", "for", "foreignObject", "foreignobject", "form",
	"formaction", "formenctype", "formmethod", "formnovalidate", "formtarget", "frame",
	"frameset", "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "headers",
	"height", "hgroup", "hidden", "high", "hr", "href", "hreflang", "html",
	"http-equiv", "i", "icon", "id", "iframe", "image", "img", "input", "inputmode",
	"ins", "integrity", "is", "isindex", "ismap", "itemid", "itemprop", "itemref",
	"itemscope", "itemtype", "kbd", "keygen", "keytype", "kind", "label", "lang",
	"legend", "li", "link", "list", "listing", "loop", "low", "main", "malignmark",
	"manifest", "map", "mark", "marquee", "math", "max", "maxlength", "media",
	"mediagroup", "menu", "menuitem", "meta", "meter", "method", "mglyph", "mi", "min",
	"minlength", "mn", "mo", "ms", "mtext", "multiple", "muted", "name", "nav", "nobr",
	"noembed", "noframes", "nomodule", "nonce", "noscript", "novalidate", "object",
	"ol", "onabort", "onafterprint", "onautocomplete", "onautocompleteerror",
	"onauxclick", "onbeforeprint", "onbeforeunload", "onblur", "oncancel", "oncanplay",
	"oncanplaythrough", "onchange", "onclick", "onclose", "oncontextmenu", "oncopy",
	"oncuechange", "oncut", "ondblclick", "ondrag", "ondragend", "ondragenter",
	"ondragexit", "ondragleave", "ondragover", "ondragstart", "ondrop",
	"ondurationchange", "onemptied", "onended", "onerror", "onfocus", "onhashchange",
	"oninput", "oninvalid", "onkeydown", "onkeypress", "onkeyup", "onlanguagechange",
	"onload", "onloadeddata", "onloadedmetadata", "onloadend", "onloadstart",
	"onmessage", "onmessageerror", "onmousedown", "onmouseenter", "onmouseleave",
	"onmousemove", "onmouseout", "onmouseover", "onmouseup", "onmousewheel",
	"onoffline", "ononline", "onpagehide", "onpageshow", "onpaste", "onpause", "onplay",
	"onplaying", "onpopstate", "onprogress", "onratechange", "onrejectionhandled",
	"onreset", "onresize", "onscroll", "onsecuritypolicyviolation", "onseeked",
	"onseeking", "onselect", "onshow", "onsort", "onstalled", "onstorage", "onsubmit",
	"onsuspend", "ontimeupdate", "ontoggle", "onunhandledrejection", "onunload",
	"onvolumechange", "onwaiting", "onwheel", "open", "optgroup", "optimum", "option",
	"output", "p", "param", "pattern", "picture", "ping", "placeholder", "plaintext",
	"playsinline", "poster", "pre", "preload", "progress", "prompt", "public", "q",
	"radiogroup", "rb", "readonly", "referrerpolicy", "rel", "required", "reversed",
	"rows", "rowspan", "rp", "rt", "rtc", "ruby", "s", "samp", "sandbox", "scope",
	"scoped", "script", "seamless", "search", "section", "select", "selected", "shape",
	"size", "sizes", "slot", "small", "sortable", "sorted", "source", "spacer", "span",
	"spellcheck", "src", "srcdoc", "srclang", "srcset", "start", "step", "strike",
	"strong", "style", "sub", "summary", "sup", "svg", "system", "tabindex", "table",
	"target", "tbody", "td", "template", "textarea", "tfoot", "th", "thead", "time",
	"title", "tr", "track", "translate", "tt", "type", "typemustmatch", "u", "ul",
	"updateviacache", "usemap", "value", "var", "video", "wbr", "width", "workertype",
	"wrap", "xmp"
]

// The name of an atom.
export fn atom_name(atom Int) String {
	if atom <= 0 { return "" }

	at := atom.to_uint64()
	if at == null or at >= ATOM_NAMES.length() { return "" }

	return ATOM_NAMES[at].clone()
}

// The atom stored for `key` in an open-addressing table: linear probing from
// `key % size`, with key 0 marking an empty slot. Returns 0 when absent.
fn lookup(keys, ids &List[Int], key Int) Int {
	size := keys.length()
	var at UInt = (key.to_uint64() or 0) % size

	while true {
		probe := keys[at]
		if probe == key { return ids[at] }
		if probe == 0 { return 0 }

		at = if at + 1 == size { 0 } else { at + 1 }
	}
}

// The atom of a lower-case name of at most six bytes, packed as length then bytes, or
// 0.
fn atom_short(key Int) Int {
	return lookup(SHORT_SLOT_KEYS, SHORT_SLOT_IDS, key)
}

// The atom whose name hashes to `hash`, or 0; the caller verifies the name.
fn atom_long(hash Int) Int {
	return lookup(LONG_SLOT_KEYS, LONG_SLOT_IDS, hash)
}

// Whether the atom is flagged in a membership table indexed by atom.
fn in_set(flags &List[Int], atom Int) Bool {
	if atom <= 0 { return false }

	at := atom.to_uint64() or 0
	if at >= flags.length() { return false }

	return flags[at] == 1
}

// Membership flags indexed by atom for `is_special_atom`.
SPECIAL_ATOMS := [
	0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1,
	1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 1, 0, 1, 0, 0, 1,
	1, 1, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0,
	1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
	0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0,
	0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
	1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0,
	0, 1, 0, 0, 0, 1
]
// Membership flags indexed by atom for `is_implied_end`.
IMPLIED_END_ATOMS := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0
]
// Membership flags indexed by atom for `is_scope_stop`.
SCOPE_STOP_ATOMS := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0
]
// Membership flags indexed by atom for `is_breakout_atom`.
BREAKOUT_ATOMS := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,
	0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0,
	1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
	0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1,
	0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 1,
	0, 0, 0, 0, 0, 0
]

export fn is_heading(atom Int) Bool {
	return atom >= A_H1 and atom <= A_H6
}

export fn stop_atom(ns, atom Int) Bool {
	if ns == NS_HTML { return is_scope_stop(atom) }
	if ns == NS_MATH { return is_math_stop(atom) }

	return is_svg_stop(atom)
}

export fn tag_matches(a, m1, m2, m3 Int) Bool {
	if a == m1 or a == m2 or a == m3 { return true }
	return m1 == -2 and is_heading(a)
}

// HTML special elements (by atom).
export fn is_special_atom(atom Int) Bool {
	return in_set(SPECIAL_ATOMS, atom)
}

// Elements whose end tags are implied.
export fn is_implied_end(atom Int) Bool {
	return in_set(IMPLIED_END_ATOMS, atom)
}

// HTML default-scope boundaries.
fn is_scope_stop(atom Int) Bool {
	return in_set(SCOPE_STOP_ATOMS, atom)
}

// MathML default-scope boundaries.
export fn is_math_stop(atom Int) Bool {
	return match atom {
		15 => true
		165 => true
		168 => true
		169 => true
		170 => true
		171 => true
		_ => false
	}
}

// SVG default-scope boundaries.
export fn is_svg_stop(atom Int) Bool {
	return match atom {
		66 => true
		89 => true
		351 => true
		_ => false
	}
}

// Table, section and row elements.
export fn is_table_context(atom Int) Bool {
	return match atom {
		341 => true
		343 => true
		347 => true
		349 => true
		352 => true
		_ => false
	}
}

// Tags that leave foreign content.
export fn is_breakout_atom(atom Int) Bool {
	return in_set(BREAKOUT_ATOMS, atom)
}

// MathML text integration points.
export fn is_math_text_atom(atom Int) Bool {
	return match atom {
		165 => true
		169 => true
		168 => true
		170 => true
		171 => true
		_ => false
	}
}
