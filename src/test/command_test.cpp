#include <base/str.h>

#include <engine/shared/json.h>

#include <game/map/document/command.h>
#include <game/map/document/document.h>
#include <game/map/document/structure.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace map_document;

// What the interface asks of the map. Every test here goes through the text,
// because that is the only way the interface has of asking - a test that
// called the structure functions directly would prove nothing about the
// entrance they are reached through.

namespace
{
	using CJson = std::unique_ptr<json_value, decltype(&json_value_free)>;

	CMapState TwoGroups()
	{
		CMapState Map;
		CGroup Background;
		Background.m_Name = "background";
		CTileLayer Sky(ETileLayerKind::TILES, 8, 4);
		Sky.m_Name = "sky";
		Background.m_vpLayers.push_back(std::make_shared<const CLayer>(std::move(Sky)));
		Map.AddGroup(std::move(Background));

		CGroup Game;
		Game.m_Name = "game";
		CTileLayer Physics(ETileLayerKind::GAME, 16, 9);
		Physics.m_Name = "Game";
		Game.m_vpLayers.push_back(std::make_shared<const CLayer>(std::move(Physics)));
		Map.AddGroup(std::move(Game));
		return Map;
	}

	class CCommands
	{
	public:
		explicit CCommands(CMapState Map) :
			m_Document(std::move(Map)) {}

		/** Sends a command and says it worked. */
		CJson Ok(const std::string &Json)
		{
			CJson pAnswer = Send(Json);
			EXPECT_TRUE(json_boolean_get(json_object_get(pAnswer.get(), "ok")))
				<< Json << " -> " << json_string_get(json_object_get(pAnswer.get(), "error"));
			return pAnswer;
		}

		/** Sends a command that has to be refused, and says why it was. */
		std::string Refused(const std::string &Json)
		{
			CJson pAnswer = Send(Json);
			EXPECT_FALSE(json_boolean_get(json_object_get(pAnswer.get(), "ok"))) << Json;
			return json_string_get(json_object_get(pAnswer.get(), "error"));
		}

		CDocument m_Document;

	private:
		CJson Send(const std::string &Json)
		{
			const std::string Answer = Apply(m_Document, Json.c_str());
			CJson pAnswer(JsonParse(Answer.c_str(), Answer.size()), json_value_free);
			EXPECT_NE(pAnswer, nullptr) << Answer;
			return pAnswer;
		}
	};

	int Number(const CJson &pAnswer, const char *pName)
	{
		return json_int_get(json_object_get(pAnswer.get(), pName));
	}
} // namespace

TEST(Command, AGroupIsAddedAndSaysWhereItWent)
{
	CCommands Commands(TwoGroups());
	const CJson pAnswer = Commands.Ok(R"({"op":"group.add","name":"new"})");
	EXPECT_EQ(Number(pAnswer, "group"), 2);
	ASSERT_EQ(Commands.m_Document.Map().NumGroups(), 3u);
	EXPECT_EQ(Commands.m_Document.Map().Group(2)->m_Name, "new");
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 2u);
	EXPECT_EQ(Commands.m_Document.History().Entry(1).m_Label, "Add group");
}

TEST(Command, ACommandMayNameItsOwnHistoryEntry)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"group.add","label":"Neue Gruppe"})");
	EXPECT_EQ(Commands.m_Document.History().Entry(1).m_Label, "Neue Gruppe");
}

TEST(Command, GroupsAreDeletedAndReordered)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"group.move","group":0,"to":1})");
	EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_Name, "game");
	Commands.Ok(R"({"op":"group.delete","group":0})");
	ASSERT_EQ(Commands.m_Document.Map().NumGroups(), 1u);
	EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_Name, "background");
}

TEST(Command, AGroupPropertyIsSetByName)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"parallaxX","value":50})");
	Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"useClipping","value":true})");
	Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"name","value":"himmel"})");
	const CGroup *pGroup = Commands.m_Document.Map().Group(0);
	EXPECT_EQ(pGroup->m_ParallaxX, 50);
	EXPECT_TRUE(pGroup->m_UseClipping);
	EXPECT_EQ(pGroup->m_Name, "himmel");
	EXPECT_EQ(Commands.m_Document.History().Entry(1).m_Label, "parallaxX");
}

TEST(Command, ALayerIsAddedWithTheSizeOfTheGameLayer)
{
	CCommands Commands(TwoGroups());
	const CJson pAnswer = Commands.Ok(R"({"op":"layer.add","group":0,"type":"tiles","kind":"front","name":"front"})");
	EXPECT_EQ(Number(pAnswer, "group"), 0);
	EXPECT_EQ(Number(pAnswer, "layer"), 1);
	const CTileLayer *pLayer = Commands.m_Document.Map().TileLayer(0, 1);
	EXPECT_EQ(pLayer->m_Kind, ETileLayerKind::FRONT);
	EXPECT_EQ(pLayer->Width(), 16);
	EXPECT_EQ(pLayer->Height(), 9);
	EXPECT_EQ(pLayer->m_Name, "front");
}

TEST(Command, ALayerMayBeAskedForAtASizeOfItsOwn)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"layer.add","group":0,"type":"tiles","width":3,"height":7})");
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 1)->Width(), 3);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 1)->Height(), 7);
}

TEST(Command, QuadAndSoundLayersCarryNoSize)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"layer.add","group":0,"type":"quads","name":"q"})");
	Commands.Ok(R"({"op":"layer.add","group":0,"type":"sounds","name":"s"})");
	EXPECT_TRUE(std::holds_alternative<CQuadLayer>(*Commands.m_Document.Map().Layer(0, 1)));
	EXPECT_TRUE(std::holds_alternative<CSoundLayer>(*Commands.m_Document.Map().Layer(0, 2)));
}

TEST(Command, ALayerIsMovedIntoAnotherGroup)
{
	CCommands Commands(TwoGroups());
	const CJson pAnswer = Commands.Ok(R"({"op":"layer.move","group":0,"layer":0,"toGroup":1,"to":0})");
	EXPECT_EQ(Number(pAnswer, "group"), 1);
	EXPECT_EQ(Number(pAnswer, "layer"), 0);
	EXPECT_EQ(Commands.m_Document.Map().NumLayers(0), 0u);
	ASSERT_EQ(Commands.m_Document.Map().NumLayers(1), 2u);
	EXPECT_EQ(LayerProperties(*Commands.m_Document.Map().Layer(1, 0)).m_Name, "sky");
}

TEST(Command, ALayerIsMovedNoFurtherThanTheEndOfItsGroup)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"layer.add","group":0,"type":"quads","name":"q"})");
	Commands.Refused(R"({"op":"layer.move","group":0,"layer":0,"toGroup":0,"to":2})");
	Commands.Ok(R"({"op":"layer.move","group":0,"layer":0,"toGroup":0,"to":1})");
	EXPECT_EQ(LayerProperties(*Commands.m_Document.Map().Layer(0, 1)).m_Name, "sky");
}

TEST(Command, ALayerLargerThanAFileCouldHoldIsRefused)
{
	CCommands Commands(TwoGroups());
	Commands.Refused(R"({"op":"layer.add","group":0,"type":"tiles","width":100000,"height":100000})");
	Commands.Refused(R"({"op":"layer.resize","group":0,"layer":0,"width":100000,"height":100000})");
	EXPECT_EQ(Commands.m_Document.Map().NumLayers(0), 1u);
}

TEST(Command, ALayerPropertyIsSetByNameAndKind)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"layer.setProp","group":0,"layer":0,"prop":"color","value":[1,2,3,4]})");
	Commands.Ok(R"({"op":"layer.setProp","group":0,"layer":0,"prop":"detail","value":true})");
	const CTileLayer *pLayer = Commands.m_Document.Map().TileLayer(0, 0);
	EXPECT_EQ(pLayer->m_Color.r, 1);
	EXPECT_EQ(pLayer->m_Color.a, 4);
	EXPECT_TRUE(pLayer->m_Detail);

	Commands.Ok(R"({"op":"layer.add","group":0,"type":"quads"})");
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.setProp","group":0,"layer":1,"prop":"color","value":[1,2,3,4]})"),
		"this layer has no 'color'");
}

TEST(Command, ALayerIsResizedAndTheRefusalsSayWhy)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"layer.resize","group":0,"layer":0,"width":20,"height":3})");
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->Width(), 20);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->Height(), 3);

	// One side on its own is the other side as it stands.
	Commands.Ok(R"({"op":"layer.resize","group":0,"layer":0,"height":9})");
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->Width(), 20);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->Height(), 9);

	EXPECT_EQ(Commands.Refused(R"({"op":"layer.resize","group":0,"layer":0,"width":0})"),
		"a layer has to be at least one tile");
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.resize","group":0,"layer":0,"width":100001})"),
		"a layer is at most 100000 tiles a side");
	Commands.Ok(R"({"op":"layer.add","group":0,"type":"quads"})");
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.resize","group":0,"layer":1,"width":4,"height":4})"),
		"that layer holds no tiles");
}

TEST(Command, GameTilesAreConstructedUnderWhatIsDrawn)
{
	CCommands Commands(TwoGroups());
	// The sky layer is 8 by 4 over a game layer of 16 by 9; two tiles in it.
	Commands.Ok(R"({"op":"layer.resize","group":0,"layer":0,"width":8,"height":4})");
	CTileLayer Drawn = *Commands.m_Document.Map().TileLayer(0, 0);
	CTile Wall = {};
	Wall.m_Index = 9;
	Drawn.m_Tiles.Set(1, 1, Wall);
	Drawn.m_Tiles.Set(2, 2, Wall);
	Commands.m_Document.Begin("Paint");
	Commands.m_Document.Edit().ReplaceLayer(0, 0, std::move(Drawn));
	Commands.m_Document.Commit();

	const CJson pAnswer = Commands.Ok(R"({"op":"layer.constructGameTiles","group":0,"layer":0,"tile":"freeze"})");
	EXPECT_EQ(Number(pAnswer, "tiles"), 2);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(1, 0)->m_Tiles.Get(1, 1).m_Index, TILE_FREEZE);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(1, 0)->m_Tiles.Get(2, 2).m_Index, TILE_FREEZE);
	EXPECT_EQ(Commands.m_Document.History().Entry(Commands.m_Document.History().NumEntries() - 1).m_Label,
		"Construct game tiles");

	EXPECT_EQ(Commands.Refused(R"({"op":"layer.constructGameTiles","group":0,"layer":0,"tile":"lava"})"),
		"there is no game tile called 'lava'");
	// The game layer is not constructed from itself.
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.constructGameTiles","group":1,"layer":0,"tile":"freeze"})"),
		"this layer does not lie over the game layer tile for tile");
}

TEST(Command, AChangeThatIsRefusedLeavesTheMapWhereItWas)
{
	CCommands Commands(TwoGroups());
	EXPECT_EQ(Commands.Refused(R"({"op":"group.setProp","group":0,"prop":"parallaxX","value":"fifty"})"),
		"that property is a whole number");
	EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_ParallaxX, 100);
	// And nothing was written down either.
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 1u);
}

TEST(Command, WhatIsNotThereIsSaidToNotBeThere)
{
	CCommands Commands(TwoGroups());
	EXPECT_EQ(Commands.Refused(R"({"op":"group.delete","group":7})"), "'group' is 7, which is not there");
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.delete","group":0,"layer":3})"), "'layer' is 3, which is not there");
	EXPECT_EQ(Commands.Refused(R"({"op":"nonsense"})"), "There is no command 'nonsense'");
	EXPECT_EQ(Commands.Refused(R"({"group":0})"), "The command has no 'op'");
	EXPECT_EQ(Commands.Refused("not json at all"), "The command is not a JSON object");
}

TEST(Command, StepsThroughTheVersionsGoThroughTheSameEntrance)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"group.add","name":"new"})");
	Commands.Ok(R"({"op":"group.add","name":"newer"})");
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"history.undo"})"), "current"), 1);
	EXPECT_EQ(Commands.m_Document.Map().NumGroups(), 3u);
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"history.redo"})"), "current"), 2);
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"history.jump","index":0})"), "current"), 0);
	EXPECT_EQ(Commands.m_Document.Map().NumGroups(), 2u);
	// One past the last entry is not an entry.
	EXPECT_EQ(Commands.Refused(R"({"op":"history.jump","index":3})"), "'index' is 3, which is not there");
}

TEST(Command, UndoAtTheStartIsNotAnErrorAndChangesNothing)
{
	CCommands Commands(TwoGroups());
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"history.undo"})"), "current"), 0);
}

TEST(Command, StepsAreRefusedWhileAChangeIsHalfMade)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"group.add"})");
	Commands.m_Document.Begin("Dragging");
	EXPECT_EQ(Commands.Refused(R"({"op":"history.undo"})"),
		"The map cannot be stepped about while it is being changed");
	Commands.m_Document.Abort();
}

TEST(Command, CommandsInsideAnOpenChangeAreOneEntry)
{
	CCommands Commands(TwoGroups());
	// What a slider does: the dragging opens the change, every step is a
	// command, and letting go closes it.
	Commands.m_Document.Begin("Parallaxe");
	for(int Parallax = 100; Parallax > 40; Parallax -= 10)
	{
		char aCommand[128];
		str_format(aCommand, sizeof(aCommand), R"({"op":"group.setProp","group":0,"prop":"parallaxX","value":%d})", Parallax);
		Commands.Ok(aCommand);
		// Every step is already what is drawn.
		EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_ParallaxX, Parallax);
	}
	Commands.m_Document.Commit();

	ASSERT_EQ(Commands.m_Document.History().NumEntries(), 2u);
	EXPECT_EQ(Commands.m_Document.History().Entry(1).m_Label, "Parallaxe");
	EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_ParallaxX, 50);
}

TEST(Command, AChangeThatChangesNothingIsNotAnEntry)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"parallaxX","value":100})");
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 1u);
}

// A number field stepped with its arrows sends one command per step. Ten
// steps are one change of one property, and the command says so by naming
// what it is of - which has to be the property and the thing it belongs to,
// or two layers' names would be the same change.
TEST(Command, ARunOfChangesOfTheSameThingIsOneEntry)
{
	CCommands Commands(TwoGroups());
	for(int Parallax = 100; Parallax > 90; --Parallax)
	{
		Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"parallaxX","merge":"group:0:parallaxX","value":)" +
			    std::to_string(Parallax) + "}");
	}
	EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_ParallaxX, 91);
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 2u);
	EXPECT_EQ(Commands.m_Document.History().Entry(1).m_Label, "parallaxX");

	// The other group's parallax is another thing, and so is another property
	// of the same group.
	Commands.Ok(R"({"op":"group.setProp","group":1,"prop":"parallaxX","merge":"group:1:parallaxX","value":50})");
	Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"parallaxY","merge":"group:0:parallaxY","value":50})");
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 4u);

	// And going back goes back over the whole run at once.
	ASSERT_TRUE(Commands.m_Document.Undo());
	ASSERT_TRUE(Commands.m_Document.Undo());
	ASSERT_TRUE(Commands.m_Document.Undo());
	EXPECT_EQ(Commands.m_Document.Map().Group(0)->m_ParallaxX, 100);
}

TEST(Command, WithoutSayingSoNothingMerges)
{
	CCommands Commands(TwoGroups());
	// From 99, because a group starts at 100 and setting it to what it
	// already is changes nothing and writes nothing.
	for(int Parallax = 99; Parallax > 94; --Parallax)
	{
		Commands.Ok(R"({"op":"group.setProp","group":0,"prop":"parallaxX","value":)" + std::to_string(Parallax) + "}");
	}
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 6u);
}

// Envelopes through the text. What they are made of is points in time order,
// so what is tested here is that the order is the document's business and not
// the caller's, and that taking one away puts right what was bound to it.

namespace
{
	CMapState WithAnEnvelope()
	{
		CMapState Map = TwoGroups();
		CEnvelope Envelope;
		Envelope.m_Name = "colour";
		Map.AddEnvelope(std::move(Envelope));
		CTileLayer Bound = *Map.TileLayer(0, 0);
		Bound.m_ColorEnvelope = 0;
		Map.ReplaceLayer(0, 0, std::move(Bound));
		return Map;
	}
	CMapState WithAPicture()
	{
		CMapState Map = TwoGroups();
		CImage Image;
		Image.m_Name = "grass";
		Image.m_External = false;
		Image.m_Width = 2;
		Image.m_Height = 2;
		Image.m_Data.Mutable().assign(2 * 2 * 4, 0x20);
		Map.AddImage(std::move(Image));
		CTileLayer Drawn = *Map.TileLayer(0, 0);
		Drawn.m_Image = 0;
		Map.ReplaceLayer(0, 0, std::move(Drawn));
		return Map;
	}
} // namespace

TEST(Command, WhatAMapSaysAboutItselfIsChangedLikeEverythingElse)
{
	CCommands Commands(TwoGroups());
	Commands.Ok(R"({"op":"info.setProp","prop":"author","value":"redix"})");
	Commands.Ok(R"({"op":"info.setProp","prop":"license","value":"CC-BY-SA"})");
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_Author, "redix");
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_License, "CC-BY-SA");
	EXPECT_EQ(Commands.Refused(R"({"op":"info.setProp","prop":"mood","value":"sunny"})"), "a map has no 'mood'");
	EXPECT_EQ(Commands.Refused(R"({"op":"info.setProp","prop":"author","value":7})"), "that is a word");

	// And it is a version like any other: one undo takes it back.
	Commands.m_Document.Undo();
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_License, "");
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_Author, "redix");
}

TEST(Command, TheLinesAServerRunsAreAddedChangedAndTakenAway)
{
	CCommands Commands(TwoGroups());
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"info.settings.add","value":"sv_deepfly 0"})"), "line"), 0);
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"info.settings.add","value":"sv_test 1"})"), "line"), 1);
	ASSERT_EQ(Commands.m_Document.Map().m_Info.m_Settings.Size(), 2u);
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_Settings[0], "sv_deepfly 0");

	Commands.Ok(R"({"op":"info.settings.set","line":1,"value":"sv_test 2"})");
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_Settings[1], "sv_test 2");

	// One line, because a line with a break in it comes back as two and then
	// the map is not the map that was written.
	EXPECT_EQ(Commands.Refused("{\"op\":\"info.settings.add\",\"value\":\"one\\ntwo\"}"), "a setting is one line");

	Commands.Ok(R"({"op":"info.settings.delete","line":0})");
	ASSERT_EQ(Commands.m_Document.Map().m_Info.m_Settings.Size(), 1u);
	EXPECT_EQ(Commands.m_Document.Map().m_Info.m_Settings[0], "sv_test 2");
	EXPECT_EQ(Commands.Refused(R"({"op":"info.settings.delete","line":5})"), "'line' is 5, which is not there");
}

TEST(Command, APictureBesideTheMapIsAddedAndNamed)
{
	CCommands Commands(WithAPicture());
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"image.add","name":"desert","width":64,"height":64})"), "image"), 1);
	const CImage *pImage = Commands.m_Document.Map().Image(1);
	ASSERT_NE(pImage, nullptr);
	EXPECT_EQ(pImage->m_Name, "desert");
	EXPECT_TRUE(pImage->m_External) << "a picture that comes through a command has no pixels";
	EXPECT_EQ(pImage->m_Width, 64);

	Commands.Ok(R"({"op":"image.setProp","image":1,"prop":"name","value":"dune"})");
	EXPECT_EQ(Commands.m_Document.Map().Image(1)->m_Name, "dune");
}

TEST(Command, APictureThatIsTakenAwayIsTakenOffTheLayersDrawnWithIt)
{
	CCommands Commands(WithAPicture());
	Commands.Ok(R"({"op":"image.add","name":"desert"})");
	// The layer is drawn with the first one; taking the second one away
	// leaves it where it is.
	Commands.Ok(R"({"op":"image.delete","image":1})");
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_Image, 0);
	// And taking away the one it uses leaves it drawn with none.
	Commands.Ok(R"({"op":"image.delete","image":0})");
	EXPECT_EQ(Commands.m_Document.Map().NumImages(), 0u);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_Image, -1);
}

TEST(Command, APictureIsMadeExternalButNotEmbeddedWithoutPixels)
{
	CCommands Commands(WithAPicture());
	// Out of the file: the pixels go, the layers stay.
	Commands.Ok(R"({"op":"image.setProp","image":0,"prop":"external","value":true})");
	EXPECT_TRUE(Commands.m_Document.Map().Image(0)->m_External);
	EXPECT_TRUE(Commands.m_Document.Map().Image(0)->m_Data.Empty());
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_Image, 0);

	// And back in again is not something a command can do, because the
	// pixels are not in it.
	EXPECT_EQ(Commands.Refused(R"({"op":"image.setProp","image":0,"prop":"external","value":false})"),
		"that picture has no pixels of its own");
	EXPECT_EQ(Commands.Refused(R"({"op":"image.add","name":""})"), "a picture needs a name");
	EXPECT_EQ(Commands.Refused(R"({"op":"image.setProp","image":0,"prop":"size","value":4})"), "a picture has no 'size'");
}

TEST(Command, AnEnvelopeIsAddedAndItsPointsGoInTimeOrder)
{
	CCommands Commands(WithAnEnvelope());
	const CJson pAdded = Commands.Ok(R"({"op":"envelope.add","name":"moving","channels":3})");
	EXPECT_EQ(Number(pAdded, "envelope"), 1);
	ASSERT_EQ(Commands.m_Document.Map().NumEnvelopes(), 2u);
	EXPECT_EQ(Commands.m_Document.Map().Envelope(1)->m_Channels, 3);

	EXPECT_EQ(Number(Commands.Ok(R"({"op":"envelope.point.add","envelope":1,"time":2000,"values":[1,2,3]})"), "point"), 0);
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"envelope.point.add","envelope":1,"time":1000,"values":[4,5,6]})"), "point"), 0);
	const CEnvelope *pEnvelope = Commands.m_Document.Map().Envelope(1);
	ASSERT_EQ(pEnvelope->m_Points.Size(), 2u);
	EXPECT_EQ(pEnvelope->m_Points[0].m_Time.GetInternal(), 1000);
	EXPECT_EQ(pEnvelope->m_Points[1].m_aValues[0], 1);

	// Dragged past its neighbour, which the answer says.
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"envelope.point.set","envelope":1,"point":0,"time":3000})"), "point"), 1);
	EXPECT_EQ(Commands.m_Document.Map().Envelope(1)->m_Points[1].m_aValues[0], 4) << "and it took its values along";

	Commands.Ok(R"({"op":"envelope.setProp","envelope":1,"prop":"synchronized","value":true})");
	EXPECT_TRUE(Commands.m_Document.Map().Envelope(1)->m_Synchronized);
}

TEST(Command, AnEnvelopeThatIsTakenAwayIsTakenOffWhatUsedIt)
{
	CCommands Commands(WithAnEnvelope());
	Commands.Ok(R"({"op":"envelope.add","name":"second"})");
	// The layer is bound to the first one; taking the second one away leaves
	// it where it is.
	Commands.Ok(R"({"op":"envelope.delete","envelope":1})");
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_ColorEnvelope, 0);
	// And taking away the one it uses leaves it bound to nothing.
	Commands.Ok(R"({"op":"envelope.delete","envelope":0})");
	EXPECT_EQ(Commands.m_Document.Map().NumEnvelopes(), 0u);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_ColorEnvelope, -1);
}

TEST(Command, TheEnvelopesNothingUsesGoInOneStep)
{
	CCommands Commands(WithAnEnvelope());
	// The layer is bound to the first; the two after it are bound to nothing,
	// and the one in the middle has the layer's binding above it to keep.
	Commands.Ok(R"({"op":"envelope.add","name":"second"})");
	Commands.Ok(R"({"op":"envelope.add","name":"third"})");
	Commands.Ok(R"({"op":"layer.setProp","group":0,"layer":0,"prop":"colorEnvelope","value":2})");
	const size_t Before = Commands.m_Document.History().NumEntries();
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"envelope.deleteUnused"})"), "envelopes"), 2);
	ASSERT_EQ(Commands.m_Document.Map().NumEnvelopes(), 1u);
	EXPECT_EQ(Commands.m_Document.Map().Envelope(0)->m_Name, "third");
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_ColorEnvelope, 0) << "the binding came down with it";
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), Before + 1) << "one entry, not two";
	EXPECT_EQ(Commands.Refused(R"({"op":"envelope.deleteUnused"})"), "every envelope is used by something");
}

TEST(Command, AnEnvelopeCommandThatMakesNoSenseIsRefused)
{
	CCommands Commands(WithAnEnvelope());
	EXPECT_EQ(Commands.Refused(R"({"op":"envelope.add","channels":2})"), "an envelope has one, three or four channels");
	EXPECT_EQ(Commands.Refused(R"({"op":"envelope.point.add","envelope":0,"time":0,"values":[1,2]})"),
		"a point carries one value for each of the envelope's channels");
	EXPECT_EQ(Commands.Refused(R"({"op":"envelope.setProp","envelope":0,"prop":"channels","value":3})"),
		"an envelope has no 'channels'");
	EXPECT_EQ(Commands.Refused(R"({"op":"envelope.point.delete","envelope":0,"point":0})"), "'point' is 0, which is not there");
	// Nothing of that reached the map.
	EXPECT_EQ(Commands.m_Document.History().NumEntries(), 1u);
}

// Quads. A page works in world units and the file holds 22.10 fixed point, so
// what is tested here is that a quad goes out and comes back as the same quad
// - and that a pivot dragged about carries its corners along, which is what a
// pivot is for.

namespace
{
	CMapState WithQuads()
	{
		CMapState Map = TwoGroups();
		CQuadLayer Quads;
		Quads.m_Name = "quads";
		CGroup Group;
		Group.m_Name = "design";
		Group.m_vpLayers.push_back(std::make_shared<const CLayer>(std::move(Quads)));
		Map.AddGroup(std::move(Group));
		CEnvelope Envelope;
		Envelope.m_Name = "colour";
		Map.AddEnvelope(std::move(Envelope));
		return Map;
	}

	const CQuadLayer &QuadsOf(const CMapState &Map)
	{
		return std::get<CQuadLayer>(*Map.Layer(2, 0));
	}
} // namespace

TEST(Command, AQuadIsAddedWhereItWasAskedFor)
{
	CCommands Commands(WithQuads());
	const CJson pAnswer = Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":320,"y":160,"width":64,"height":32})");
	EXPECT_EQ(Number(pAnswer, "quad"), 0);
	ASSERT_EQ(QuadsOf(Commands.m_Document.Map()).m_Quads.Size(), 1u);

	const CQuad &Quad = QuadsOf(Commands.m_Document.Map()).m_Quads[0];
	EXPECT_EQ(fx2i(Quad.m_aPoints[0].x), 320 - 32) << "top left";
	EXPECT_EQ(fx2i(Quad.m_aPoints[3].y), 160 + 16) << "bottom right";
	EXPECT_EQ(fx2i(Quad.m_aPoints[4].x), 320) << "the pivot is where it was put";
	EXPECT_EQ(Quad.m_aColors[0].r, 255);
	EXPECT_EQ(Quad.m_PosEnv, -1);
}

TEST(Command, DraggingThePivotCarriesTheCornersAlong)
{
	CCommands Commands(WithQuads());
	Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":100,"y":100,"width":40,"height":40})");
	// One corner on its own: only that corner moves.
	Commands.Ok(R"({"op":"quad.setPoint","group":2,"layer":0,"quad":0,"point":0,"x":50,"y":60})");
	EXPECT_EQ(fx2i(QuadsOf(Commands.m_Document.Map()).m_Quads[0].m_aPoints[0].x), 50);
	EXPECT_EQ(fx2i(QuadsOf(Commands.m_Document.Map()).m_Quads[0].m_aPoints[1].x), 120) << "the other corner stayed";

	// The pivot: everything moves with it, by what it moved.
	Commands.Ok(R"({"op":"quad.setPoint","group":2,"layer":0,"quad":0,"point":4,"x":200,"y":100})");
	const CQuad &Quad = QuadsOf(Commands.m_Document.Map()).m_Quads[0];
	EXPECT_EQ(fx2i(Quad.m_aPoints[4].x), 200);
	EXPECT_EQ(fx2i(Quad.m_aPoints[0].x), 150) << "the corner came along";
	EXPECT_EQ(fx2i(Quad.m_aPoints[0].y), 60) << "and did not move in the other direction";
}

namespace
{
	CMapState WithSounds()
	{
		CMapState Map = TwoGroups();
		CSoundLayer Sounds;
		Sounds.m_Name = "sounds";
		CGroup Group;
		Group.m_Name = "audible";
		Group.m_vpLayers.push_back(std::make_shared<const CLayer>(std::move(Sounds)));
		Map.AddGroup(std::move(Group));
		CEnvelope Envelope;
		Envelope.m_Name = "volume";
		Map.AddEnvelope(std::move(Envelope));
		return Map;
	}

	const CSoundLayer &SoundsOf(const CMapState &Map)
	{
		return std::get<CSoundLayer>(*Map.Layer(2, 0));
	}
} // namespace

TEST(Command, ASoundSourceIsPlacedMovedAndTakenOut)
{
	CCommands Commands(WithSounds());
	const CJson pAnswer = Commands.Ok(R"({"op":"source.add","group":2,"layer":0,"x":320,"y":160,"radius":48})");
	EXPECT_EQ(Number(pAnswer, "source"), 0);
	ASSERT_EQ(SoundsOf(Commands.m_Document.Map()).m_Sources.Size(), 1u);
	EXPECT_EQ(fx2i(SoundsOf(Commands.m_Document.Map()).m_Sources[0].m_Position.x), 320);
	EXPECT_EQ(SoundsOf(Commands.m_Document.Map()).m_Sources[0].m_Shape.m_Circle.m_Radius, 48);

	Commands.Ok(R"({"op":"source.setPoint","group":2,"layer":0,"source":0,"x":40,"y":50})");
	EXPECT_EQ(fx2i(SoundsOf(Commands.m_Document.Map()).m_Sources[0].m_Position.y), 50);

	Commands.Ok(R"({"op":"source.delete","group":2,"layer":0,"source":0})");
	EXPECT_EQ(SoundsOf(Commands.m_Document.Map()).m_Sources.Size(), 0u);

	EXPECT_EQ(Commands.Refused(R"({"op":"source.add","group":0,"layer":0,"x":0,"y":0})"), "that layer holds no sounds");
	EXPECT_EQ(Commands.Refused(R"({"op":"source.add","group":2,"layer":0,"x":0,"y":0,"radius":0})"),
		"a source is heard within something");
}

TEST(Command, WhatASoundSourceIsHeardWithinIsOneThingOrTheOther)
{
	CCommands Commands(WithSounds());
	Commands.Ok(R"({"op":"source.add","group":2,"layer":0,"x":0,"y":0})");
	const auto &&Source = [&Commands]() { return SoundsOf(Commands.m_Document.Map()).m_Sources[0]; };

	// A circle has a radius and no sides.
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"radius","value":64})");
	EXPECT_EQ(Source().m_Shape.m_Circle.m_Radius, 64);
	EXPECT_EQ(Commands.Refused(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"width","value":10})"),
		"this source is heard within a circle");

	// Becoming a rectangle brings a size with it rather than keeping whatever
	// stood in the same place in the union.
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"shape","value":"rectangle"})");
	EXPECT_EQ(Source().m_Shape.m_Type, CSoundShape::SHAPE_RECTANGLE);
	EXPECT_EQ(fx2i(Source().m_Shape.m_Rectangle.m_Width), 192);
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"height","value":64})");
	EXPECT_EQ(fx2i(Source().m_Shape.m_Rectangle.m_Height), 64);
	EXPECT_EQ(Commands.Refused(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"radius","value":10})"),
		"this source is heard within a rectangle");
	EXPECT_EQ(Commands.Refused(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"shape","value":"triangle"})"),
		"a source is heard within a circle or a rectangle");

	// Asking for the shape it already has changes nothing about its size.
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"shape","value":"rectangle"})");
	EXPECT_EQ(fx2i(Source().m_Shape.m_Rectangle.m_Height), 64);

	// The rest are fields, and a binding names an envelope the map has.
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"loop","value":false})");
	EXPECT_EQ(Source().m_Loop, 0);
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"falloff","value":300})");
	EXPECT_EQ(Source().m_Falloff, 255) << "a falloff is a byte";
	Commands.Ok(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"soundEnv","value":0})");
	EXPECT_EQ(Source().m_SoundEnv, 0);
	EXPECT_EQ(Commands.Refused(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"soundEnv","value":1})"),
		"there is no such envelope");
	EXPECT_EQ(Commands.Refused(R"({"op":"source.setProp","group":2,"layer":0,"source":0,"prop":"pitch","value":1})"),
		"a sound source has no 'pitch'");
}

TEST(Command, TextIsTypedIntoALayerThatDrawsAndNotIntoOneThatDoesNot)
{
	CCommands Commands(TwoGroups());
	const CJson pTyped = Commands.Ok(R"({"op":"layer.type","group":0,"layer":0,"x":1,"y":1,"text":"HI"})");
	EXPECT_EQ(Number(pTyped, "tiles"), 2);
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_Tiles.Get(1, 1).m_Index, 8) << "H is the eighth letter";
	EXPECT_EQ(Commands.m_Document.Map().TileLayer(0, 0)->m_Tiles.Get(2, 1).m_Index, 9);

	// A physics layer other than the game and front layers draws nothing of
	// its own - its tiles are air and its meaning sits beside them - so there
	// is nothing for a letter to be drawn with.
	Commands.Ok(R"({"op":"layer.add","group":1,"type":"tiles","kind":"tele","name":"tele"})");
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.type","group":1,"layer":1,"x":0,"y":0,"text":"HI"})"),
		"a physics layer draws no letters");
	EXPECT_EQ(Commands.Refused(R"({"op":"layer.type","group":0,"layer":0,"x":0,"y":0})"), "The command has no 'text'");
}

TEST(Command, TheKnifeCutsAPieceOutOfAQuadAndItKeepsWhatItWasCutFrom)
{
	CCommands Commands(WithQuads());
	// A quad 128 wide and 128 tall about (128, 128), so its corners are at
	// 64 and 192 - and colours that differ from corner to corner, so that a
	// piece cut out of it can be held against where it came from.
	Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":128,"y":128,"width":128,"height":128})");
	for(int Corner = 0; Corner < 4; ++Corner)
	{
		const std::string Set = R"({"op":"quad.setColor","group":2,"layer":0,"quad":0,"corner":)" +
					std::to_string(Corner) + R"(,"value":[)" + std::to_string(Corner * 80) + R"(,0,0,255]})";
		Commands.Ok(Set);
	}
	// And the whole picture across it, so a piece keeps the part of the
	// picture it sits over.
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":0,"u":0,"v":0})");
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":1,"u":1024,"v":0})");
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":2,"u":0,"v":1024})");
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":3,"u":1024,"v":1024})");

	// The middle quarter of it, clicked round as a ring.
	const CJson pCut = Commands.Ok(
		R"({"op":"quad.carve","group":2,"layer":0,"quad":0,"points":[96,96,160,96,160,160,96,160]})");
	EXPECT_EQ(Number(pCut, "quad"), 1);
	ASSERT_EQ(QuadsOf(Commands.m_Document.Map()).m_Quads.Size(), 2u) << "the quad it was cut from stays";

	const CQuad &Piece = QuadsOf(Commands.m_Document.Map()).m_Quads[1];
	EXPECT_EQ(fx2i(Piece.m_aPoints[0].x), 96);
	EXPECT_EQ(fx2i(Piece.m_aPoints[1].x), 160) << "the ring became two rows";
	EXPECT_EQ(fx2i(Piece.m_aPoints[2].y), 160);
	EXPECT_EQ(fx2i(Piece.m_aPoints[4].x), 128) << "the pivot in the middle of the piece";
	EXPECT_EQ(fx2i(Piece.m_aPoints[4].y), 128);

	// A quarter in from each edge is a quarter of the way through every
	// mixture, so the corner colours come out a quarter and three quarters
	// of the way between the old ones: 0, 80, 160, 240 becomes 60, 100, 180, 140.
	EXPECT_EQ(Piece.m_aColors[0].r, 60);
	EXPECT_EQ(Piece.m_aColors[1].r, 100);
	EXPECT_EQ(Piece.m_aColors[2].r, 140);
	EXPECT_EQ(Piece.m_aColors[3].r, 180);
	// And the part of the picture it sits over is the middle quarter of it.
	EXPECT_EQ(Piece.m_aTexcoords[0].x, 256);
	EXPECT_EQ(Piece.m_aTexcoords[0].y, 256);
	EXPECT_EQ(Piece.m_aTexcoords[3].x, 768);
	EXPECT_EQ(Piece.m_aTexcoords[3].y, 768);
}

TEST(Command, TheKnifeCutsInsideTheQuadAndNowhereElse)
{
	CCommands Commands(WithQuads());
	Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":128,"y":128,"width":128,"height":128})");
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.carve","group":2,"layer":0,"quad":0,"points":[96,96,300,96,160,160,96,160]})"),
		"a knife cuts inside the quad, not outside it");
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.carve","group":2,"layer":0,"quad":0,"points":[96,96,160,96]})"),
		"a knife cuts along four places, which is eight numbers");
	EXPECT_EQ(QuadsOf(Commands.m_Document.Map()).m_Quads.Size(), 1u);

	// The same four places clicked the other way round cover the same piece of
	// map. Which corner is which differs, and it does not matter: what each
	// corner shows comes from where it sits rather than from which corner it
	// is, so the piece looks the same either way.
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":0,"u":0,"v":0})");
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":1,"u":1024,"v":0})");
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":2,"u":0,"v":1024})");
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":3,"u":1024,"v":1024})");
	Commands.Ok(R"({"op":"quad.carve","group":2,"layer":0,"quad":0,"points":[96,96,160,96,160,160,96,160]})");
	Commands.Ok(R"({"op":"quad.carve","group":2,"layer":0,"quad":0,"points":[96,160,160,160,160,96,96,96]})");
	ASSERT_EQ(QuadsOf(Commands.m_Document.Map()).m_Quads.Size(), 3u);

	const auto &&Places = [](const CQuad &Quad) {
		std::vector<std::pair<int, int>> vPlaces;
		vPlaces.reserve(4);
		for(size_t Corner = 0; Corner < 4; ++Corner)
			vPlaces.emplace_back(fx2i(Quad.m_aPoints[Corner].x), fx2i(Quad.m_aPoints[Corner].y));
		std::sort(vPlaces.begin(), vPlaces.end());
		return vPlaces;
	};
	const CQuad &One = QuadsOf(Commands.m_Document.Map()).m_Quads[1];
	const CQuad &Other = QuadsOf(Commands.m_Document.Map()).m_Quads[2];
	EXPECT_EQ(Places(One), Places(Other)) << "the same four places";

	// A quarter of the way in on the map is a quarter of the way into the
	// picture, whichever corner is standing there.
	for(const CQuad *pPiece : {&One, &Other})
	{
		for(size_t Corner = 0; Corner < 4; ++Corner)
		{
			EXPECT_EQ(pPiece->m_aTexcoords[Corner].x, (fx2i(pPiece->m_aPoints[Corner].x) - 64) * 8);
			EXPECT_EQ(pPiece->m_aTexcoords[Corner].y, (fx2i(pPiece->m_aPoints[Corner].y) - 64) * 8);
		}
	}
}

TEST(Command, ASoundFileIsAddedNamedAndTakenOffTheLayersPlayingIt)
{
	CCommands Commands(WithSounds());
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"sound.add","name":"wind"})"), "sound"), 0);
	EXPECT_EQ(Number(Commands.Ok(R"({"op":"sound.add","name":"rain"})"), "sound"), 1);
	const map_document::CSound *pSound = Commands.m_Document.Map().Sound(1);
	ASSERT_NE(pSound, nullptr);
	EXPECT_EQ(pSound->m_Name, "rain");
	EXPECT_TRUE(pSound->m_External) << "a sound that comes through a command has no bytes";

	Commands.Ok(R"({"op":"sound.setProp","sound":1,"prop":"name","value":"drizzle"})");
	EXPECT_EQ(Commands.m_Document.Map().Sound(1)->m_Name, "drizzle");

	// The layer plays the second one; taking the first one away moves it up.
	Commands.Ok(R"({"op":"layer.setProp","group":2,"layer":0,"prop":"sound","value":1})");
	Commands.Ok(R"({"op":"sound.delete","sound":0})");
	EXPECT_EQ(SoundsOf(Commands.m_Document.Map()).m_Sound, 0);
	// And taking away the one it plays leaves it silent.
	Commands.Ok(R"({"op":"sound.delete","sound":0})");
	EXPECT_EQ(Commands.m_Document.Map().NumSounds(), 0u);
	EXPECT_EQ(SoundsOf(Commands.m_Document.Map()).m_Sound, -1);
}

TEST(Command, ASoundIsMadeExternalButNotEmbeddedWithoutBytes)
{
	CCommands Commands(WithSounds());
	Commands.Ok(R"({"op":"sound.add","name":"wind"})");
	// It came in beside the map, so there are no bytes to go back to.
	EXPECT_EQ(Commands.Refused(R"({"op":"sound.setProp","sound":0,"prop":"external","value":false})"),
		"that sound has no bytes of its own");
	EXPECT_EQ(Commands.Refused(R"({"op":"sound.add","name":""})"), "a sound needs a name");
	EXPECT_EQ(Commands.Refused(R"({"op":"sound.setProp","sound":0,"prop":"bytes","value":4})"), "a sound has no 'bytes'");
	EXPECT_EQ(Commands.Refused(R"({"op":"sound.setProp","sound":0,"prop":"name","value":""})"), "a name is a word");
}

TEST(Command, AQuadsCornersAreMovedAroundInThePicture)
{
	CCommands Commands(WithQuads());
	Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":0,"y":0})");
	// 1024 is the whole picture across, so this corner sits three pictures in.
	Commands.Ok(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":1,"u":3072,"v":0})");
	const CQuad &Quad = QuadsOf(Commands.m_Document.Map()).m_Quads[0];
	EXPECT_EQ(Quad.m_aTexcoords[1].x, 3072);
	EXPECT_EQ(Quad.m_aTexcoords[1].y, 0);
	EXPECT_EQ(Quad.m_aTexcoords[0].x, 0) << "the other corners are left alone";

	EXPECT_EQ(Commands.Refused(R"({"op":"quad.setTexcoord","group":2,"layer":0,"quad":0,"corner":4,"u":0,"v":0})"),
		"'corner' is 4, which is not there");
}

TEST(Command, AQuadIsPutIntoShapeByName)
{
	CCommands Commands(WithQuads());
	Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":0,"y":0,"width":70,"height":40})");
	Commands.Ok(R"({"op":"quad.shape","group":2,"layer":0,"quad":0,"shape":"align","grid":32})");
	const CQuad &Quad = QuadsOf(Commands.m_Document.Map()).m_Quads[0];
	EXPECT_EQ(fx2i(Quad.m_aPoints[0].x), -32);
	EXPECT_EQ(fx2i(Quad.m_aPoints[1].x), 32);

	EXPECT_EQ(Commands.Refused(R"({"op":"quad.shape","group":2,"layer":0,"quad":0,"shape":"round"})"),
		"there is no way of shaping a quad called 'round'");
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.shape","group":2,"layer":0,"quad":0,"shape":"align","grid":0})"),
		"a grid is at least one unit wide");
	// The layer is drawn with no picture, so there are no proportions.
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.shape","group":2,"layer":0,"quad":0,"shape":"aspect"})"),
		"this layer is drawn with no picture, so it has no proportions");
	// And a refused shaping leaves the map and the history where they were.
	EXPECT_EQ(fx2i(QuadsOf(Commands.m_Document.Map()).m_Quads[0].m_aPoints[0].x), -32);
}

TEST(Command, AQuadsColoursAndEnvelopesAreSetAndChecked)
{
	CCommands Commands(WithQuads());
	Commands.Ok(R"({"op":"quad.add","group":2,"layer":0,"x":0,"y":0})");
	Commands.Ok(R"({"op":"quad.setColor","group":2,"layer":0,"quad":0,"corner":1,"value":[10,20,30,40]})");
	const CQuad &Quad = QuadsOf(Commands.m_Document.Map()).m_Quads[0];
	EXPECT_EQ(Quad.m_aColors[1].g, 20);
	EXPECT_EQ(Quad.m_aColors[0].g, 255) << "the other corners are left alone";

	Commands.Ok(R"({"op":"quad.setProp","group":2,"layer":0,"quad":0,"prop":"colorEnv","value":0})");
	EXPECT_EQ(QuadsOf(Commands.m_Document.Map()).m_Quads[0].m_ColorEnv, 0);
	// There is one envelope, so binding to the second one is not a binding.
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.setProp","group":2,"layer":0,"quad":0,"prop":"colorEnv","value":1})"),
		"there is no such envelope");
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.add","group":0,"layer":0,"x":0,"y":0})"), "that layer holds no quads");
	EXPECT_EQ(Commands.Refused(R"({"op":"quad.delete","group":2,"layer":0,"quad":1})"), "'quad' is 1, which is not there");

	Commands.Ok(R"({"op":"quad.delete","group":2,"layer":0,"quad":0})");
	EXPECT_EQ(QuadsOf(Commands.m_Document.Map()).m_Quads.Size(), 0u);
}
